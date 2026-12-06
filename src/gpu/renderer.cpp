// SPDX-License-Identifier: GPL-3.0-or-later
#include "gpu/renderer.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cassert>
#include <cmath>
#include <compare>
#include <cstring>
#include <condition_variable>
#include <deque>
#include <filesystem>
#include <functional>
#include <future>
#include <map>
#include <set>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include <intrin.h>
#include <windows.h>
#include <psapi.h>

#include "base/log.h"
#include "base/png.h"
#include "core/addrspace.h"
#include "gpu/shader_packs.h"
#include "host/dlss.h"
#include "host/upscaler.h"
#include "host/gamepad.h"
#include "host/notice.h"
#include "host/sound.h"
#include "libs/videodec.h"
#include "host/window.h"
#include "kernel/time.h"
#include "core/debug_moment.h"
#include "core/replay.h"
#include "core/runtime.h"
#include "core/sampler.h"
#include "gpu/gcn_interp.h"
#include "gpu/gcn_spirv.h"
#include "gpu/pipeline_list.h"
#include "gpu/fps_counter.h"
#include "gpu/present_blit.h"
#include "gpu/steady_blend.h"
#include "gpu/spirv.h"
#include "gpu/textures.h"
#include "gpu/timing_limits.h"
#include "host/presenter.h"
#include "host/progress_window.h"
#include "kernel/memory.h"
#include "libs/gnm_pm4.h"
#include "libs/videoout.h"
#if __has_include("translator_stamp.h")
#include "translator_stamp.h" // made by the build (tools/translator_stamp.cmake)
#else
#define SSN_TRANSLATOR_SOURCE_HASH 0ull // built without it (tools\check.ps1): the program file's date counts
#endif

// Register numbers used here (the GPU's, relative to their space):
//
//   context  0x000 depth render control (bit 0 / bit 1: the draw clears depth / stencil)
//            0x002 depth view (bits 0..10: the layer drawn into)
//            0x008 / 0x009 depth range of the bounds test   0x00A / 0x00B stencil / depth clear value
//            0x00C / 0x00D screen scissor   0x090 / 0x091 generic scissor   0x094 / 0x095 viewport's
//            0x010 depth info (bits 0..1: 0 = no depth)   0x011 stencil info (bit 0: there is one)
//            0x014 / 0x015 depth / stencil address / 256
//            0x08E colour target write masks, four bits a target
//            0x102 number added to every index
//            0x105..0x108 blend constant   0x10B stencil operations
//            0x10C / 0x10D stencil values, front / back: reference, mask, write mask, value written
//            0x10F..0x114 viewport: x scale, x offset, y scale, y offset, z scale, z offset
//            0x191 + n which vertex parameter feeds pixel attribute n
//            0x1B3 / 0x1B4 what the rasteriser hands the pixel program, and in which registers
//            0x1C5 how the pixel program packs each colour it writes, four bits a target
//            0x1E0 + n blending of colour target n (bit 30: on; factors and function below it)
//            0x200 depth control (bit 0 stencil test, 1 depth test, 2 depth write, 3 bounds test,
//                  4..6 depth comparison, 7 separate back-face stencil, 8..10 / 20..22 stencil
//                  comparison front / back)
//            0x202 colour control (bits 4..6: 0 = no colour written, 1 = normal drawing)
//            0x204 clipping control (bit 19: clip space z runs from 0 to w; clear: from -w to w)
//            0x205 polygon control (bits 0..1 faces culled, 2 winding, 11..12 depth offset on)
//            0x2DF..0x2E1 depth offset: clamp, slope scale (in 1/16), constant
//            0x318 + 15 * n colour target n: address / 256; + 3: layer; + 4: its format word
//   shader   0x008 / 0x009 pixel program address, 0x00C..0x01B its 16 user-data registers
//            0x048 / 0x049 vertex program address, 0x04C..0x05B its 16 user-data registers
//   user     0x242 primitive type (4 = triangle list, 5 fan, 6 strip, 0x13 quads)
namespace Gpu::Renderer {
namespace {

using Host::Presenter::Graphics;

constexpr const char* kLog = "gpu.render";
constexpr u32 kSpaceSize = 0x400;
constexpr u32 kQuadIndexWords = 1u << 21; // room for the triangle indices of the quads of one flush, twice
                                          // (two halves: StageBase and the functions after it)
constexpr u32 kMostProbes = 16384;        // gpu_probe: pixels looked at in one frame
constexpr u32 kTimeMarks = 512;           // gpu_times: readings of the card's clock in one batch
constexpr u32 kTextureQueries = 8192;     // two timestamps per traced GPU conversion
constexpr u32 kBatches = 512;             // batches of commands: one recorded, the others may be ahead
                                          // (two frames of them with PresentAhead)
constexpr u32 kOcclusionSlots = 32;       // occlusion query slots of each batch (OcclusionDump)
constexpr u32 kQuadArgsWords = 5 * 8192;  // BuildQuadProgram: room for 4096 draws' arguments, twice
constexpr u32 kQuadScratchIndices = 16u << 20; // and for 8M triangle indices, twice
constexpr u32 kQuadPatternQuads = 1u << 18; // quads the fixed pattern covers
                                          // (the game has runs of a dozen one-dispatch batches)
constexpr u64 kStageBytes = 128ull << 20; // room for the written pages on their way into the card, twice
constexpr u64 kDetileBytes = 64ull << 20; // gpu_card_textures: room for textures put in row order, per batch
constexpr u64 kSyncChunk = 256ull << 10;  // the grain of the "hot" parts of the game's memory
// gpu_sync_heat: frames a part stays hot after a write (60 until 19/11/2026).
u16 SyncHeat() { return static_cast<u16>(Config::Get().gpu_sync_heat); }
// gpu_sync_gap: quiet chunks one question about written pages may span between two parts asked about
// (fewer questions, but every page of the gap is walked by Windows too).
u64 SyncGap() { return Config::Get().gpu_sync_gap; }
constexpr u32 kWidth = 1920; // the game's own picture size
constexpr u32 kHeight = 1080;
constexpr VkFormat kDepthFormat = VK_FORMAT_D32_SFLOAT_S8_UINT;
constexpr u32 kLargestSide = 8192;
constexpr u32 kMostLayers = 64;
constexpr u32 kMostStackedLayers = 2048; // of a picture whose layers the game draws at their own addresses
constexpr u32 kAspectColour = 0, kAspectDepth = 1, kAspectStencil = 2;
// Where SetDrawState keeps what each of its calls last set (three words a call; a face's stencil
// takes four calls: operations, compare mask, write mask, reference).
constexpr u32 kSetDepthTest = 0, kSetDepthWrite = 3, kSetDepthCompare = 6, kSetStencilTest = 9, kSetFrontStencil = 12,
              kSetBackStencil = 24, kSetCull = 36, kSetFrontFace = 39, kSetDepthBiasOn = 42, kSetDepthBias = 45,
              kSetBlendConstants = 48, kSetFeedback = 54, kSetDepthBoundsOn = 57, kSetDepthBounds = 60,
              kDrawStateValues = 63;
constexpr VkShaderStageFlags kAllStages =
    VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT | VK_SHADER_STAGE_COMPUTE_BIT;
constexpr u32 kBokehPixel = 0xA55DAC75;
constexpr u32 kBokehDrawPixel = 0x08076CE9;
constexpr u32 kBokehGdsByte = 0x400;
constexpr u32 kCheckVertices = 255; // vertices compared per program by translator_check
constexpr u64 kVertexCheckRetryFrames = 30;
constexpr u8 kVertexCheckTries = 3;     // further tries of a variant whose inputs on the card differed
constexpr u8 kVertexCheckGaveUp = 0xFF; // VertexVariant::check_tries once those ran out: not tried again
constexpr u64 kCheckInputBytes = 16ull << 20; // pages read by a shader check
// compute_check (docs/compute-check.md): the card's words copied for one check (the inputs the
// interpreter read, and the words it wrote before and after the dispatch).
constexpr u64 kComputeCheckBytes = 64ull << 20;
constexpr u32 kMaxTargets = 8;

// A translated vertex or pixel program. With gpu_translate_ahead the helper threads translate it
// (QueueTranslation) while the game goes on, as they make the pipelines: until it is ready, its
// draws are left out, as while their pipeline is made. The game's thread notes the outcome
// (counters, warnings) the first time it sees it (`noted`).
enum : u8 { kTranslating, kTranslated, kNotTranslated };

struct VertexVariant {
    // translator_check: tries left for a variant whose inputs on the card differed from the game's
    // pages when it was checked (a copy of memory that was late), and the frame of the last try.
    // Zero: not waiting for a try (never tried, or compared). kVertexCheckGaveUp: every try failed.
    mutable u8 check_tries = 0;
    mutable u64 check_frame = 0;
    std::atomic<u8> state{kTranslating};
    std::vector<u32> spirv;
    u32 parameters = 0;
    s32 call_register = -1;
    std::string error, flow_fallback; // set by whoever translated it
    bool noted = false;
    mutable u64 spirv_hash = 0; // of `spirv`, once translated (PipelineContentHash; the game's thread)
    // What it is translated from, for the shared cache and the lists of pipelines. The
    // game's thread sets `recorded` when it can identify all the code and inputs.
    PipelineList::VertexPart part;
    bool recorded = false;
};

// The tables of programs (by address: a multiple of 256) and of their variants (by a key that is
// already a hash, Mix): one multiply, with the high bits folded down because the table looks at
// the low ones. Searching std::map's trees, two to four times a draw, showed in the profiles.
struct KeyHash {
    size_t operator()(u64 value) const {
        const u64 h = value * 0x9E3779B97F4A7C15ull;
        return static_cast<size_t>(h ^ (h >> 29));
    }
};

struct VertexFetch {
    Gcn::CodeSnapshot code;
    Gcn::VertexLayout layout;
    // By the buffers' strides and formats and the textures' kinds.
    std::unordered_map<u64, VertexVariant*, KeyHash> variants;
};

struct VertexProgram {
    bool check_gave_up = false;
    s32 call_register = -1;
    std::unordered_map<u64, VertexFetch, KeyHash> fetches; // by fetch routine (0: none)
};

struct PixelVariant {
    std::atomic<u8> state{kTranslating};
    std::vector<u32> spirv;
    u32 targets = 0;
    std::vector<u8> stored; // storage images, in set 2 binding order
    u8 texture_kinds[Gcn::kMaxProgramTextures] = {}; // for moment_texture_slots
    std::string error, flow_fallback; // set by whoever translated it
    bool reads_textures = false;
    bool dual_source = false; // translated for two-colour blending: its pipelines use the second colour
    bool debug = false;       // gpu_debug_ps: writes an attribute's values instead of colours, unblended
    u32 instructions = 0, blocks = 0;
    bool noted = false;
    mutable u64 spirv_hash = 0; // of `spirv`, once translated (PipelineContentHash; the game's thread)
    PipelineList::PixelPart part; // as VertexVariant::part (NotePixelPart)
    bool recorded = false;
};

struct PixelProgram {
    u64 revision = 0;
    Gcn::CodeSnapshot code;
    Gcn::ProgramInfo info;
    std::unordered_map<u64, PixelVariant*, KeyHash> variants; // by the GPU state the translation depends on
    u8 dof_blur = 0; // dof_ps4_step: 0 not looked at, 1 the depth of field's blur, 2 another program
};

struct ComputeVariant {
    bool ok = false;
    bool stores_formatted = false; // writes a buffer through its format (Gcn::Translation)
    std::vector<u8> stored; // the textures it writes
    VkPipeline pipeline = VK_NULL_HANDLE;
};

struct ComputeProgram {
    Gcn::CodeSnapshot code;
    bool format_warned = false; // a buffer it writes through a format the translator does not convert
    Gcn::ProgramInfo info;
    std::set<u64> foreseen; // register combinations already looked at by ForeseeDispatch
    std::unordered_map<u64, ComputeVariant, KeyHash> variants;
};

// Everything a pipeline is made from. The graphics driver needs a few tenths of a second to make
// one, so helper threads do that; until a pipeline is ready, the draws that need it are left out
// and the game does not wait.
struct PipelineKey {
    const VertexVariant* vertex = nullptr;
    const PixelVariant* pixel = nullptr;         // null: no pixel stage, or the stand-in
    std::array<VkFormat, kMaxTargets> formats{}; // per colour target; undefined = none
    std::array<u32, kMaxTargets> blend{};        // per colour target: its blend register, 0 = off
    u32 write_mask = 0;                          // four bits a target
    VkPrimitiveTopology topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    bool depth = false;                          // there is a depth picture
    bool depth_clamp = false;                    // depth is clamped, not clipped
    bool stand_in = false;                       // the stand-in pixel program
    bool z_minus_w_to_w = false;                 // the game's clip space
    bool capture = false;                        // for translator_check: positions into a buffer
    auto operator<=>(const PipelineKey&) const = default;
};

struct Pipeline {
    enum : u8 { kWaiting, kReady, kRefused };
    std::atomic<u8> state{kWaiting};
    std::atomic<VkPipeline> pipeline{VK_NULL_HANDLE};
};

struct PipelineContent {
    u8 state = Pipeline::kWaiting;
    VkPipeline pipeline = VK_NULL_HANDLE;
    std::vector<Pipeline*> waiting;
};

struct Job {
    PipelineContent* pipeline;
    PipelineKey key;
    u64 content = 0; // PipelineContentHash: the name its record is kept under (0: none)
};

// The cache of compute programs. The driver needs from a few tenths of a second to over a second
// to make a compute pipeline it has not seen (its own disk cache then makes the same one in
// about a millisecond), and the game waits for it: unlike a draw, a dispatch is never left out
// while its pipeline is made, because what it writes may be needed for good (a particle system
// that sets up its lists once). So every compute program the game runs is kept in
// local\cache\compute: a copy of its code and of the GPU state its translation depends on, one
// file each, named by a hash of all that (KeepRecord). When the card gets the game's memory,
// the helper threads translate those copies and make their pipelines while the game goes on; a
// dispatch whose program and state match one takes its pipeline, makes it itself when no helper
// has begun it yet, or waits for the helper that has (TakePrepared).
struct Prepared {
    enum : u8 { kQueued, kRunning, kDone };
    std::atomic<u8> state{kQueued};
    u64 hash = 0;
    std::wstring file;      // empty: made in this run (record below, or by the game's thread)
    std::vector<u8> record; // a record seen ahead in a command buffer (ForeseeDispatch)
    bool scanned = false;   // ... or rather found in the game's memory before any dispatch (TakeScanned)
    bool kept = false;      // that record is in local\cache now (the game's thread, once it took it)
    // Set by whoever ran it, before the state becomes kDone.
    VkPipeline pipeline = VK_NULL_HANDLE; // null: the copy could not be read, translated or made
    u64 address = 0;                      // where the copy was taken
    bool uses_address = false;            // Gcn::Translation::uses_address: only for a program there
    bool stores_formatted = false;
    std::vector<u8> stored;
    u32 instructions = 0, blocks = 0;
    size_t words = 0;
    std::string flow_fallback;
    double driver_ms = 0; // the driver's time making the pipeline
};

// A view of a picture for reading it as a texture, and its slot in the texture array.
struct TextureView {
    VkImageView view = VK_NULL_HANDLE;
    u32 slot = 0;  // 0: the cache had no slot for it (it reads as the stand-in); asked for again
    u64 asked = 0; // when the slot was last asked for (Log::Milliseconds)
};

// A picture the game draws into, known by where it lies in the game's memory and by its size and
// format: the game uses the same memory for different pictures at different times of a frame.
struct Target {
    u64 address = 0;
    u64 stencil_address = 0; // depth pictures: where the game keeps the stencil values
    u32 width = 0, height = 0, layers = 1, levels = 1;
    bool depth = false;
    bool general = false;    // a compute program writes it: it stays in the layout for everything
    u32 swap = 0;            // colour: the order of the components in the game's memory
    bool order_warned = false; // a compute program wrote it through another order: said once
    VkFormat format = VK_FORMAT_UNDEFINED;
    VkImage image = VK_NULL_HANDLE;
    VkDeviceMemory image_memory = VK_NULL_HANDLE;
    VkDeviceSize image_bytes = 0;
    std::vector<VkImageView> layer_views; // for drawing into one layer
    VkImageLayout layout = VK_IMAGE_LAYOUT_UNDEFINED;
    bool fresh = true;       // nothing drawn yet: zeroed on first use
    bool retired = false;    // the guest released its backing block
    u64 written = 0;         // the draw counter when it was last drawn into
    u64 written_in_frame = 0;
    // Draws left out while their pipeline was made (NoteWaiting): the last frame in which the game
    // asked to draw into this picture, and how many of that frame's draws were left out. When the
    // game does not draw into it again in the very next frame, the picture stays without them for
    // longer (in the tunnel and the city: two shadow pictures drawn in turns, a frame each, and a
    // chain of small ones drawn every eighth frame; none that is drawn once and never again).
    u64 asked_in_frame = 0;
    u32 left_out_then = 0;
    std::map<u64, TextureView> texture_views;
    std::map<u32, VkImageView> written_views; // by level, for compute programs that write it
    std::unique_ptr<Target> copy; // read in its place while it is being drawn into
    u64 copied_in_pass = 0;
};

// What draws go into: up to eight colour pictures and a depth picture, one layer of each.
struct Scope {
    std::array<Target*, kMaxTargets> colours{};
    std::array<u32, kMaxTargets> layers{};
    Target* depth = nullptr;
    u32 depth_layer = 0;
    bool depth_read_only = false; // a draw reads the depth picture as a texture
    bool operator==(const Scope&) const = default;
};

enum SyncLookKind : u32 {
    kWholeLook, kHotLook, kAskedLook, kLateFlagsLook, kCopyBackLook, kTextureLook, kMixedLook, kSyncLookKindCount
};

enum AskHistory : u8 { kFirstAsk, kSameCallAsk, kLaterCallAsk, kAskHistoryCount };
constexpr u8 kAskGap = 2 * kAskHistoryCount;
enum SyncCallKind : u8 { kOutsideCall, kGraphicsCall, kComputeCall, kSyncCallKindCount };
constexpr const char* kSyncCallNames[] = {"outside call", "graphics", "compute"};
thread_local u64 g_sync_submission = 0; // graphics can release the walker while waiting for presentation

bool TrackSyncCall() {
    static const auto& config = Config::Get();
    static const bool track = (config.gpu_times && config.gpu_look_counts) || config.gpu_ask_once != 0 ||
                              config.gpu_late_done == 2 || config.gpu_late_memo != 0;
    return track;
}

struct AskOnce {
    struct Chunk {
        u64 frame = 0, submission = 0; // previous explicit ask (the baseline in audit mode)
        u64 kept_frame = 0, kept_sweep = 0, kept_submission = 0; // previous explicit ask kept by the cut
        u8 kind = 0;
    };
    std::vector<Chunk> history;
    std::vector<u32> kept;
    std::vector<std::pair<u64, u64>> kept_runs;
    u64 sweep = 0;
    u64 baseline_questions = 0, kept_questions = 0, omitted_pages = 0, found = 0, failed_takes = 0;
};

struct LateFlagLook {
    struct Entry {
        u64 mark = 0;
        u64 submission = ~0ull;
    };
    struct Audit {
        u64 eligible = 0, found = 0, omitted_found = 0, failed_peeks = 0, failed_counters = 0;
        u64 failed_takes = 0;
        std::vector<std::pair<u64, u64>> kept_runs;
    };
    std::vector<Entry> entries; // one per late_flags range, only with an experiment enabled
    Audit done, memo;
};

// gpu_times: the same questions as pace_looks, and the staging copies they feed.
struct SyncLookPace {
    struct Look {
        u64 questions = 0, spanned = 0, found = 0, ticks = 0;
    };
    struct Page {
        u64 stage_stamp = 0;
        u32 owner = 0; // first look in this SyncMemory to return the page (one-based)
    };
    struct Split {
        u64 ranges = 0, spanned = 0, found = 0;
    };
    struct Totals {
        std::array<Look, kSyncLookKindCount> looks{};
        std::array<std::array<Split, kAskGap + 1>, kSyncCallKindCount> asks{};
        std::array<Split, 2> late{}; // exact input ranges, first and repeat in this frame
        std::array<u64, 4> look_sizes{}, batch_sizes{};
        u64 stage_bytes = 0, noted_bytes = 0, repeated_pages = 0, extra_page_copies = 0;
        u64 syncs = 0, hot_sweeps = 0, with_late = 0;
        u64 asked_gap_pages = 0, hot_gap_pages = 0, hot_unknown_pages = 0;
        u64 mixed_with_late = 0, mixed_with_late_pages = 0;
    } total;
    u64 hot_gap_pages = 0;
    bool hot_gaps_known = false;
    std::vector<std::pair<std::pair<u64, u64>, u32>> must_look_sources;
    std::map<std::pair<u64, u64>, u64> late_seen;
    u64 late_frame = 0;
    struct LateRange {
        u64 start, end;
        bool repeat;
    };
    std::vector<LateRange> late_ranges;
    std::vector<Page> pages;
    std::vector<u32> owned_pages;
    std::vector<u64> look_bytes;

    void BeginSync(u64 memory_size) {
        for (const u32 page : owned_pages) {
            pages[page].owner = 0;
        }
        owned_pages.clear();
        look_bytes.clear();
        pages.resize((memory_size + 0xFFF) / 0x1000);
        ++total.syncs;
    }

    u32 BeginLook() {
        look_bytes.push_back(0);
        ++total.look_sizes[0]; // a look that takes nothing to staging belongs in the first bucket
        return static_cast<u32>(look_bytes.size());
    }

    void FoundPage(u64 offset, u32 look) {
        const u32 page = static_cast<u32>(offset / 0x1000);
        if (pages[page].owner == 0) {
            pages[page].owner = look;
            owned_pages.push_back(page);
        }
    }

    static size_t SizeBucket(u64 bytes) {
        if (bytes < (64ull << 10)) {
            return 0;
        }
        if (bytes < (512ull << 10)) {
            return 1;
        }
        return bytes <= (2ull << 20) ? 2 : 3;
    }

    // The final regions are disjoint, but LeaveOut can leave two fragments of the same page.
    void Staged(const std::vector<VkBufferCopy>& regions, u64 bytes, u64 frame) {
        ++total.batch_sizes[SizeBucket(bytes)];
        total.stage_bytes += bytes;
        const u64 stamp = (frame + 1) << 1; // low bit means this page has already been counted as repeated
        u64 previous = ~0ull;
        for (const VkBufferCopy& region : regions) {
            const u64 end = region.dstOffset + region.size;
            for (u64 at = region.dstOffset; at < end;) {
                const u64 index = at / 0x1000;
                const u64 next = std::min(end, (index + 1) * 0x1000);
                Page& page = pages[index];
                if (page.owner != 0) {
                    look_bytes[page.owner - 1] += next - at;
                } else {
                    total.noted_bytes += next - at;
                }
                if (index != previous) {
                    if ((page.stage_stamp & ~1ull) == stamp) {
                        ++total.extra_page_copies;
                        total.repeated_pages += page.stage_stamp == stamp ? 1 : 0;
                        page.stage_stamp = stamp | 1;
                    } else {
                        page.stage_stamp = stamp;
                    }
                    previous = index;
                }
                at = next;
            }
        }
        for (const u64 staged : look_bytes) {
            const size_t bucket = SizeBucket(staged);
            if (bucket != 0) {
                --total.look_sizes[0];
                ++total.look_sizes[bucket];
            }
        }
    }
};

struct State {
    bool enabled = false;
    bool broken = false; // something basic failed: nothing more is drawn
    const Graphics* g = nullptr;

    // The game's GPU registers, as the command stream sets them.
    u32 sh[kSpaceSize] = {};
    u32 ctx[kSpaceSize] = {};
    u32 uconfig[kSpaceSize] = {};
    std::map<u32, std::unique_ptr<u32[]>> queue_sh; // the shader registers of each compute queue
    u32 index_type = 0;
    u32 instances = 1;
    // Indirect draws and dispatches: the base of their arguments (SET_BASE); the index buffer of
    // the draws that do not name one (INDEX_BASE, INDEX_BUFFER_SIZE, or the last DRAW_INDEX_2);
    // and, while DrawIndirect records one, where its arguments are, how many and how far apart.
    u64 indirect_base = 0, index_base = 0;
    u32 index_max = 0;
    u64 indirect_args = 0; // 0: the counts are in the packet
    u32 indirect_count = 1, indirect_stride = 0;
    bool indirect_indexed = false;
    u32 frame_indirect = 0, frame_indirect_left = 0; // for the log
    // Indirect draws of quads (BuildQuadProgram): its pipeline; the scratch buffer it writes
    // (arguments from word 0, indices from kQuadArgsWords on) and how much of it the batches
    // recorded since nothing was on its way use; the fixed index pattern of quads without an
    // index buffer; and, for the draw being recorded, where its new arguments are.
    VkPipeline quad_pipeline = VK_NULL_HANDLE;
    VkBuffer quad_scratch = VK_NULL_HANDLE, quad_pattern = VK_NULL_HANDLE;
    u32 quad_args_used = 0, quad_scratch_indices_used = 0;
    std::vector<u32> quad_draw_args; // words of the scratch buffer
    bool quad_draw_indexed = false;
    VkBuffer quad_indices = VK_NULL_HANDLE; // quad lists as triangle lists: indices made per draw
    u32* quad_index_data = nullptr;
    u32 quad_index_used = 0;
    u64 frame = 1;
    // button_icons_find_all: what this frame drew with, as (pixel program, texture address) pairs;
    // F9 writes it to local\capturesrame-sig-<frame>.txt (to recognise a screen by its draws).
    std::vector<std::pair<u64, u64>> frame_signature;

    VkCommandPool pool = VK_NULL_HANDLE;
    VkCommandPool batch_pool = VK_NULL_HANDLE; // the batches' command buffers alone (gpu_record_thread)
    VkCommandBuffer commands = VK_NULL_HANDLE; // the frame's draws
    VkCommandBuffer side = VK_NULL_HANDLE;     // presenting and checks
    VkFence fence = VK_NULL_HANDLE;
    VkDescriptorSet memory_set = VK_NULL_HANDLE;
    u8* global_store = nullptr; // the GPU's global store, as the processor sees it
    VkBuffer store_buffer = VK_NULL_HANDLE; // and its buffer on the card
    // CardCopy: the parts of the game's memory (offsets, [start, end)) that copies of the batch
    // being recorded write, and those of the batches sent ahead that have not run yet.
    std::vector<std::pair<u64, u64>> batch_copied, late_copied;
    // CardCopy: copies and fills recorded one after the other share their barriers (EndCopyRun closes
    // the run); what each wrote (0 the card's copy, 1 the store, 2 the game's pages; start, end), for a
    // later copy of the run that reads or writes it.
    bool copy_run = false;
    std::vector<std::array<u64, 3>> copy_run_written;
    u32 frame_card_copies = 0;
    u64 inside_cycles_start = 0, pace_inside_cycles = 0; // gpu_times: the walker's thread's own cycles
    double pace_send_ms = 0;                            // and the time in vkQueueSubmit for batches sent ahead
    // A compute program that writes through a buffer whose place could not be followed is in the
    // batch being recorded, or in so many of the batches on their way: any part of the memory may
    // still be written (WritesPending).
    bool batch_unknown = false;
    u32 flying_unknown = 0;
    // PresentAhead. Per batch on its way (as `flying`): bit 0 it writes the game's memory, bit 1
    // through a buffer of unknown place. The places of batches that are on their way. How many of
    // the first batches on their way, and of the ranges kept for them, are of the frame before
    // the one being recorded. Batches sent ahead so far, and how many of them are known to have
    // run (for the walker's held-back writes). Which half of the staging and quad buffers the
    // frame being recorded takes its room from. The window's picture the batch being sent fills.
    std::vector<u8> flying_flags;
    std::array<bool, kBatches> batch_busy{};
    size_t prev_flying = 0, prev_late_flags = 0, prev_late_copied = 0;
    u64 sent_count = 0, done_count = 0, prev_sent_count = 0;
    u32 half = 0;
    const Host::Presenter::Target* present_target = nullptr;
    u64 frames_ahead = 0;
    VkBuffer watch_buffer[2] = {}; // gpu_watch_* with PresentAhead: this frame's readback and the one before
    const u8* watch_data[2] = {};
    bool watch_due = false;        // the frame before this one has a readback to look at
    VkDescriptorSet texture_set = VK_NULL_HANDLE;
    VkPipelineLayout layout = VK_NULL_HANDLE;
    VkShaderModule stand_in = VK_NULL_HANDLE;
    VkPipeline copy_back_pipeline = VK_NULL_HANDLE; // BuildCopyBackProgram
    // gpu_card_textures: a texture's levels put in row order by the card (BuildDetileProgram), from
    // the game's memory as the card holds it into this buffer (set 0, binding 6), then copied
    // into the texture's image.
    VkBuffer detile_buffer = VK_NULL_HANDLE;
    VkPipeline detile_pipeline = VK_NULL_HANDLE;
    u64 detile_used = 0; // of detile_buffer, by the batch being recorded
    Target blank;           // shown when a frame has no draws
    Target capture_picture; // gpu_save: the shown picture as 8-bit colours
    GammaBlit gamma_blit;
    GammaBlit fg_blit; // frame_generation: the same copy for the HUD-less picture, with slots of its own
    FpsCounter fps_counter;
    float last_output_gamma = 0.0f; // log the first final copy, including neutral gamma
    Textures::Cache textures;

    // The game's memory as the card sees it.
    VkBuffer memory = VK_NULL_HANDLE;
    u64 memory_base = 0, memory_size = 0;
    // The game's own pages as a buffer. `memory` is what programs read: a copy of them inside
    // the card's memory, or the same buffer when there is no copy.
    VkBuffer host_memory = VK_NULL_HANDLE;
    VkCommandBuffer sync = VK_NULL_HANDLE; // the commands that bring the copy up to date
    std::vector<VkBufferCopy> sync_regions;
    std::vector<u64> sync_pages;
    std::future<std::vector<u64>> whole_pages; // gpu_early_whole_look: the look on its way
    // gpu_look_audit: what only the once-a-frame whole look finds. The pages it found are classed
    // when the next look comes: in a part a program's reads asked for since (its batch's look finds
    // them anyway), in a part only a texture lies on, or in a part nothing read.
    std::vector<u64> chunk_asked_frame;   // per part: the last frame a program's reads asked for it
    std::vector<u64> chunk_texture_frame; // per part: the last frame a texture lying on it was used
    std::vector<u32> look_found;          // the part of each page the last look found
    u64 look_found_frame = 0;
    u64 look_pages = 0, look_by_programs = 0, look_by_textures = 0, look_frames = 0;
    std::atomic<u64> whole_look_us{0};         // its helper's own time, summed for the pace line,
    std::atomic<u32> whole_looks{0};           // and how many looks that was
    bool whole_pending = false;
    VkSemaphore timeline = VK_NULL_HANDLE; // raised by every batch sent ahead (gpu_deliver_late)
    u64 timeline_sent = 0;                 // the value the last of them raises it to
    std::vector<u16> chunk_heat;                // per kSyncChunk of the memory: frames it stays hot
    std::vector<u64> chunk_written;             // per kSyncChunk: the frame of the last write known there
                                                // (found by a look, or made by the card: StampWritten)
    u64 census_wakes[2] = {}, census_quiet[2] = {}; // gpu_track_census, since the last pace line: parts
                                                    // written again after a long / short quiet, and parts
                                                    // that reached that quiet (would have been locked)
    u64 census_asked_questions[2] = {}, census_asked_parts[2] = {}; // the parts asked for: [0] questions only
    double census_asked_ms[2] = {};                                 // about long-quiet parts, [1] the others
    // gpu_sync_whole_always: pages the usual looks of a batch would have missed, per chunk, for the
    // periodic audit line; and what that line counted over.
    std::map<u64, u32> audit_missed;
    u64 audit_batches = 0, audit_missed_pages = 0, audit_logged_frame = 0;
    std::vector<std::pair<u64, u64>> hot_runs;  // the hot parts, as offsets [start, end)
    // The buffers the batch's compute programs write, as offsets [start, end) into the memory:
    // copied from the card's copy back to the game's pages when the batch ends.
    std::vector<std::pair<u64, u64>> copy_back;
    u64 frame_copied_back = 0;                  // bytes this frame
    u32 frame_write_conflicts = 0;              // copied-back pieces the game wrote too, this frame
    VkBuffer written_flags = VK_NULL_HANDLE;    // one word per piece of the memory programs wrote
    VkBuffer written_lines = VK_NULL_HANDLE;    // one byte per 64-byte line they wrote (binding 4)
    VkBuffer written_flags_read = VK_NULL_HANDLE; // where the renderer reads them from
    const u32* written_flags_data = nullptr;
    u64 written_pieces = 0;
    std::vector<u32> asked_chunks;              // quiet parts the programs of this batch point at
    std::vector<u32> chunk_asked;               // per part: the batch it was last put on that list in
    u32 sync_batch = 1;                         // counts the looks
    struct Touched {                            // a buffer or table already noted in this batch
        u64 base = 0, bytes = 0;
        u32 batch = 0;
    };
    std::array<Touched, 8192> touched;
    // gpu_touch_audit: what the other way of finding a draw's reads would ask about in this batch
    // (as asked_chunks, chunk_asked and touched), and over the pace window the parts only one way
    // asks about and the parts both do.
    std::vector<u32> audit_chunks;
    std::vector<u32> chunk_audit;
    std::array<Touched, 8192> touched_audit;
    u64 audit_only_real = 0, audit_only_other = 0, audit_both = 0;
    u64 touch_programs = 0, touch_guessed = 0; // programs whose reads were taken from their analysis, and
                                               // of those the ones guessed from their user data instead
    const Gcn::ProgramResources* vertex_resources = nullptr; // the draw's programs' analysis (VertexFor,
    const Gcn::ProgramResources* pixel_resources = nullptr;  // PixelFor), for TouchProgram
    std::vector<std::pair<u64, u64>> places;                 // Gcn::ReadPlaces, kept from draw to draw
    bool sync_whole_due = true;                 // the next look takes all of the memory (once a frame)
    u32 frame_synced_pages = 0; // pages copied this frame
    double frame_sync_ms = 0;   // time spent asking which pages were written, and recording the copies
    // gpu_times: sums over the last frames, for the "pace" line.
    double pace_ms = 0, pace_card_ms = 0, pace_wait_ms = 0, pace_sync_ms = 0, pace_slowest = 0;
    u32 pace_frames = 0;
    // gpu_times: where the walker's own time of a frame goes, in ticks of the processor's clock.
    // 0..5: parts of a draw (targets, asking for memory, vertex program, pixel program, pipeline,
    // recording); 6: dispatches; 7: draws in all.
    u64 part_ticks[8] = {};
    std::vector<Gcn::TextureWords> pixel_textures; // PixelFor's scratch
    u32 pixel_target_mask = 0; // which sampled slots PixelFor resolved through render targets
    std::vector<u64> pixel_descriptors, vertex_descriptors, compute_descriptors;
    u64 traced_draw = 0;
    std::vector<Gcn::SamplerWords> pixel_samplers;
    // The textures the vertex program of the draw at hand reads, as VertexFor found them, for
    // VertexTextureSlots (the fog of glass, effects and particles: a cube and a small picture).
    std::vector<Gcn::TextureWords> vertex_textures;
    std::vector<Gcn::SamplerWords> vertex_samplers;
    struct VertexTexture {
        Target* target;
        u32 aspect;
        Textures::Shape shape;
        u8 kind;
    };
    VertexTexture vertex_found[Gcn::kMaxVertexTextures] = {};
    u32 vertex_texture_count = 0; // 0: the program reads none (or the reads give zero)
    u64 vertex_texture_draws = 0; // draws whose vertex program read a texture
    u64 pixel_ticks[5] = {}; // inside PixelFor: resources, setup and targets, variant, texture slots, samplers
    double pace_pixel_ms[5] = {};
    u64 pace_pixel_asks = 0, pace_pixel_reused = 0; // PixelFor calls, and those answered as the draw before (gpu_pixel_memo)
    u64 pace_pixel_same_textures = 0; // answered as the draw before after reading the same textures (gpu_pixel_memo_textures)
    u64 pace_target_asks = 0, pace_target_reused = 0; // draws' pictures found, and taken from the draw before (gpu_target_memo)
    // WaitMark (the gpu deliverer's waits for the card before it makes the held-back writes the game
    // waits for): microseconds waited, waits, and the batches the card still had to run when each began.
    std::atomic<u64> mark_wait_us{0}, mark_waits{0}, mark_batches_left{0};
    u64 frame_ticks_start = 0;
    bool timing = false; // gpu_times, read once per frame: the per-draw clock readings below run only with it
    double pace_part_ms[8] = {};
    double pace_sync_part_ms[3] = {}; // of finding written pages: the whole look, hot parts, parts asked for
    u64 pace_stage_helped = 0; // gpu_stage_copy_helper: looks whose bytes two threads copied
    u64 pace_looks = 0, pace_looked_pages = 0; // logical questions on the sync thread, and pages they spanned
    SyncLookPace sync_look_pace;
    AskOnce ask_once;
    SyncCallKind sync_call = kOutsideCall;
    u64 sync_submission = 0;
    u32 gap_audit_lines = 0;                   // gpu_sync_gap_audit lines logged
    LARGE_INTEGER inside_start{};                    // a submission of the game's is being walked since then
    double frame_inside_ms = 0, pace_inside_ms = 0; // time the game's submissions spent in here
    u32 flush_reasons[8] = {};  // batches sent this frame, by what made them go (FlushFor)
    // Calls of the game's that handed over command buffers (OnGameCall), and the one during which
    // the hot parts of the memory were last looked at: the later batches of a call do not look
    // again, since the data a call's draws read was written before the game made it; what the
    // command stream writes during the call is noted instead (NoteWrite).
    u64 submission = 0, hot_looked = ~0ull;
    // Pages the command stream itself wrote (labels, data, copies: NoteWrite), as offsets into the
    // memory: they reach the card's copy with the next batch, whatever the looks find.
    std::vector<std::pair<u64, u64>> noted;
    // The buffers the batch's compute programs write (offsets into the memory): looked at before
    // every such batch even inside a call, so that what another thread of the game wrote there
    // meanwhile reaches the card's copy first and is not wiped when the batch's results are
    // copied back piece by piece.
    std::vector<std::pair<u64, u64>> must_look;
    // gpu_times: the game's calls of a frame (when each started and ended), for the log.
    std::string call_notes;
    u64 traced_written = 0; // gpu_trace_dispatch: the first buffer the traced program writes
    double call_at = -1;
    bool call_compute = false;
    u32 call_batches = 0;
    bool memory_failed = false;

    // What is being recorded into `commands`.
    bool recording = false; // `commands` is open
    bool in_scope = false;  // inside a rendering scope
    Scope scope;
    Scope pass_targets;     // of the last draw; a change starts a new pass
    u64 pass = 1;
    u64 draw_counter = 0;
    u32 recorded_draws = 0;
    const char* flush_by = nullptr; // the packet that makes OnSubmitEnd cut the batch (gpu_times notes)
    u64 flush_count = 0;            // batches ended and handed to the card, ahead or waited for (FlushCount)
    std::vector<std::array<u64, 3>> recorded; // of each recorded draw: programs and first colour address
    Target* shown = nullptr;       // a picture asked for by a setting
    Target* last_colour = nullptr; // the picture the frame drew into last

    std::unordered_map<u64, VertexProgram, KeyHash> vertex_programs; // by address
    std::unordered_map<u64, PixelProgram, KeyHash> pixel_programs;
    u64 pixel_revision = 0;
    // Keep previously used compute pipelines alive for batches that still refer to them.
    std::unordered_map<u64, std::vector<std::unique_ptr<ComputeProgram>>, KeyHash> compute_programs;
    std::deque<VertexVariant> vertex_variants;
    std::deque<PixelVariant> pixel_variants;
    std::unordered_map<u64, VertexVariant*, KeyHash> vertex_content; // by translation key
    std::unordered_map<u64, PixelVariant*, KeyHash> pixel_content;
    // A successful bounded-code inspection holds for every non-overlapping placement of
    // the same spans (see Gcn::InspectGraphicsCode).
    std::map<std::array<u64, 5>, Gcn::GraphicsCodeUse> vertex_code_use;
    std::map<std::pair<u64, u32>, Gcn::GraphicsCodeUse> pixel_code_use;
    std::map<PipelineKey, Pipeline> pipelines;
    Pipeline* last_pipeline = nullptr; // the last draw's (gpu_pipeline_memo), and its key
    PipelineKey last_pipeline_key;
    // Compute programs write textures through small descriptor sets, one per combination.
    VkDescriptorPool written_pool = VK_NULL_HANDLE;
    VkDescriptorSetLayout written_layout = VK_NULL_HANDLE;
    std::map<std::array<VkImageView, Gcn::kStorageSlots>, VkDescriptorSet> written_sets;
    Target written_stand_in;
    u32 compute_translated = 0, compute_failed = 0;
    u32 frame_dispatches = 0, frame_dispatches_left = 0;
    // What compute programs write reaches later work only through a memory barrier, as on the
    // PS4, where the command stream asks for it (a cache flush, a wait, a partial flush) between
    // dispatches; a draw after them always gets one. Kept across batches: a barrier also covers
    // what earlier batches on the queue did.
    bool compute_wrote = false; // a dispatch that writes memory since the last barrier
    bool sync_asked = false;    // the command stream asked for its writes to be seen since then
    u32 frame_compute_barriers = 0;
    u64 total_dispatches = 0;
    std::deque<Target> targets;
    // The pictures at each address (also by the stencil's address, and by the address of a layer
    // drawn at its own address), in the order they were added. Asked about ~25,000 times a frame
    // (every texture of every draw): a hash map, not a tree.
    std::unordered_map<u64, std::vector<Target*>> by_address;
    u64 target_changes = 0; // pictures added, listed at another address, grown or retired (gpu_target_memo)
    u64 target_bytes = 0;   // card memory taken by pictures, also the old images of grown ones (never freed)
    u64 card_budget = 0, card_usage = 0; // the card's memory at the last look (FollowCardMemory): what Windows
                                         // lets the port use, and what it uses
    ULONGLONG card_memory_looked = 0;    // GetTickCount64 of that look
    // gpu_mirror_sparse: the copy of the game's memory as a sparse buffer (StartSparse, MakeResident).
    bool sparse = false;
    u64 sparse_block = 0;               // bytes of one block (64 KiB)
    u64 sparse_resource = 0;            // the buffer's size as the driver counts it
    u32 sparse_type = ~0u;              // the memory type under the blocks
    std::vector<u8> resident;           // per block: 1 card memory is under it; 0 none; 2 none and a write
                                        // was lost there (filled from the game's pages when memory comes back)
    u64 sparse_owed = 0;                // blocks marked 2
    std::vector<VkDeviceMemory> sparse_pools; // 64 MiB pieces of card memory the blocks are cut from
    u64 sparse_pool_used = 0;           // bytes handed out of the last one
    std::future<VkDeviceMemory> sparse_spare; // the next piece, asked for ahead on another thread
    std::vector<VkDeviceMemory> sparse_reserve; // pieces kept for when the card has no room (used then only)
    std::future<VkDeviceMemory> sparse_topping; // a reserve piece being asked for on another thread
    ULONGLONG sparse_topup_failed = 0;   // GetTickCount64 of the last failed top-up
    u32 sparse_reserve_used = 0;
    u64 resident_blocks = 0;
    u32 sparse_times = 0;               // since the start: times blocks were given memory while running
    u64 sparse_added = 0;               // ... and how many blocks
    double sparse_ms = 0;               // ... and the time it took (the card waited for each time)
    u64 sparse_missed = 0;              // gpu_mirror_sparse_test: writes left on blocks with no memory
    u64 sparse_lost = 0;                // pieces a program wrote on blocks with no memory (not sent back)
    ULONGLONG sparse_failed_at = 0;     // GetTickCount64 when card memory for blocks last ran out
    ULONGLONG sparse_failed_said = 0;   // ... and when the log last said so

    // Work for the helper threads that make pipelines.
    SRWLOCK jobs_lock = SRWLOCK_INIT;
    CONDITION_VARIABLE jobs_wake = CONDITION_VARIABLE_INIT;
    std::deque<Job> jobs;
    // Vertex and pixel programs to translate (gpu_translate_ahead), under jobs_lock: the helpers
    // take them before the pipelines, which need them.
    std::deque<std::function<void()>> translate_jobs;
    std::atomic<u64> translate_microseconds{0}; // the helpers' time translating them
    u32 helpers = 0;
    std::atomic<u32> made{0}, refused{0};
    std::atomic<u64> driver_microseconds{0};
    // One handle and one job per SPIR-V pair and fixed state. On a miss the draw's entry above
    // receives that handle or subscribes to the same job. Hits use only the draw's entry.
    SRWLOCK pipeline_content_lock = SRWLOCK_INIT;
    std::unordered_map<u64, PipelineContent, KeyHash> pipeline_content;
    // The records of earlier runs wait behind live jobs (under jobs_lock).
    std::deque<std::wstring> premade_jobs;
    std::atomic<u32> premade_made{0}, shared_ready{0}, premade_listed{0}, premade_kept{0};
    // The driver's pipeline cache, kept in <user_dir>\gpu between runs (OpenDriverCache), and how
    // many pipelines had been made when it was last written (SaveDriverCache).
    VkPipelineCache pipeline_cache = VK_NULL_HANDLE;
    u32 cache_saved_made = 0;
    std::atomic<bool> cache_saving{false};
    // The lists of pipelines (gpu/pipeline_list.h): the names of the recipes they held at the start
    // and of those added since (NoteRecipe), and the code the store holds (StoreCode; the kind's
    // letter mixed in). Both on the game's thread.
    std::unordered_set<u64> listed_recipes;
    std::unordered_set<u64> stored_code;
    bool prepared_at_start = false; // gpu_prepare_at_start ran (PrepareAtStart)
    u32 recipes_new = 0, recipes_missed = 0; // met in this run: in no list; listed but not made at the start
    // The cache of compute programs (Prepared), by RecordHash: the records of earlier runs, added
    // when the card gets the memory, and the programs made since (the game's thread adds them;
    // the helpers only hold pointers to entries). Its jobs wait behind the pipelines of draws.
    std::map<u64, std::unique_ptr<Prepared>> prepared;
    // Under jobs_lock. The helpers take the programs seen ahead first (the game's thread will
    // stop for them), then the pipelines of draws (a draw is only left out), then the backlog of
    // the start.
    std::deque<Prepared*> foresee_jobs, prepare_jobs;
    std::atomic<u32> prepared_made{0}, prepared_failed{0};
    std::atomic<u64> prepare_microseconds{0};
    u32 prepared_listed = 0; // records of earlier runs
    u32 prepared_used = 0, prepared_waited = 0, copies_used = 0, records_kept = 0;
    u32 foreseen_queued = 0, foreseen_used = 0;
    // Compute programs found in the game's memory before their first dispatch (ProgramScanner):
    // the pages the game wrote, waiting to be looked through, and the records found in them,
    // waiting for the game's thread (TakeScanned). Both under scan_lock.
    SRWLOCK scan_lock = SRWLOCK_INIT;
    CONDITION_VARIABLE scan_wake = CONDITION_VARIABLE_INIT;
    std::vector<std::pair<u64, u64>> scan_ranges; // addresses [start, end)
    std::vector<std::array<u32, 7>> scan_found;
    bool scan_started = false;
    bool foresee_back = false; // a program without textures was missing from `prepared` despite packs_ready:
                               // the look ahead (Foresee) runs again for the rest of the run
    bool packs_ready = false; // the cache holds the programs of the game's files (KeepPackProgramsNow):
                              // the game's memory is then not looked through
    std::atomic<u64> scan_bytes{0}, scan_microseconds{0}, scan_passes{0};
    std::atomic<u32> scan_done{0};      // of the programs sent to the helpers: made (or failed)
    std::atomic<bool> holding{false};   // the game's thread is waiting for them (HoldForPrograms)
    CONDITION_VARIABLE hold_wake = CONDITION_VARIABLE_INIT; // the helpers that only work meanwhile
    u32 holds = 0;                      // times the game was held for more than 50 ms
    double hold_ms = 0;
    u32 scan_records = 0, scan_queued = 0, scan_used = 0; // records taken; new programs of them; used
    double scan_take_ms = 0;                               // the game's thread's time taking them
    u32 scan_sh[kSpaceSize] = {};                          // the registers of a record, for ForeseeDispatch
    double foresee_ms = 0; // the game's thread's time walking command buffers ahead
    // Hitches (frames over 50 ms): compute pipelines made on the game's thread, and the totals at
    // the start of the frame, to tell what the frame spent.
    double compute_create_ms = 0;
    double hitch_translate_ms = 0, hitch_compute_create_ms = 0, hitch_textures_ms = 0;
    Textures::Cache::Split hitch_split; // the texture cache's parts at the last frame's end
    u64 record_load_ticks = 0;          // this frame: reading kept translations (vertex and pixel) ...
    u32 record_loads = 0;               // ... and how many were looked for
    u32 hitch_programs = 0;

    // translator_check
    VkBuffer capture = VK_NULL_HANDLE;
    const float* capture_data = nullptr;
    VkBuffer vertex_check_buffer = VK_NULL_HANDLE;
    const u32* vertex_check_data = nullptr;
    const VertexVariant* vertex_check_stale_variant = nullptr;
    u64 vertex_check_stale_program = 0;
    u32 checked = 0, agreed = 0, vertex_inputs_differed = 0;
    u32 vertex_never_compared = 0; // program keys with a variant whose check ran out of tries
    u32 vertex_check_pending = 0;  // variants whose inputs differed and that still wait for another try
    u64 checked_vertices = 0;
    double worst = 0;

    // compute_check (docs/compute-check.md): where the card's words are copied, what was tried per
    // program, the instructions that kept programs out, and the totals.
    VkBuffer check_buffer = VK_NULL_HANDLE;
    u8* check_data = nullptr;
    std::map<u64, u8> check_tries;   // per program and variant: attempts made, kCheckDone once compared
    std::map<u64, u8> check_probes;  // per program (CheckedProgram): what ProbeCompute found
    std::map<u32, std::pair<u32, u32>> check_missing; // instruction class -> programs, an example word
    struct ComputeCheckTotals {
        u32 checked = 0, agreed = 0, differed = 0, differed_rounding = 0; // differed only in Rounded or
                                                                          // Float words
        u32 inputs_differed = 0, copy_back_lost = 0, outside_copy_back = 0, inconclusive = 0;
        // Programs left out by the gate (WantComputeCheck), and by the probe.
        u32 left_no_writes = 0, left_unknown_place = 0, left_textures = 0, left_lockstep = 0;
        u32 unsupported = 0; // with an instruction the interpreter lacks
        u32 runnable = 0;    // whose group 0 the interpreter ran to the end
        u64 threads = 0, words = 0;
        double worst = 0;    // largest relative difference of a Float word that agreed
        double probe_ms = 0; // the probes' time
        double ms = 0;       // all the time the checks took
    } compute_check;

    VkBuffer readback = VK_NULL_HANDLE;
    const u8* readback_data = nullptr;
    // gpu_save_all: 16-bit float pictures also as their raw texels (the PNG clips them at 1)
    VkBuffer raw_readback = VK_NULL_HANDLE;
    const u8* raw_readback_data = nullptr;

    // Of the frame being drawn: draws done, and draws left out by reason.
    u32 frame_draws = 0, frame_clears = 0, frame_waiting = 0, frame_no_vertex = 0, frame_no_pixel = 0;
    // Draws left out while a helper made their program or pipeline: since the last 10 s line and in
    // all, the frames that had any, and those into a picture the game did not draw into again in
    // the next frame (missing there for longer than a frame).
    u64 waiting_draws = 0, waiting_draws_before = 0, waiting_lost = 0, waiting_lost_before = 0;
    u32 waiting_frames = 0, waiting_frames_before = 0;
    u64 last_waiting_frame = 0;
    u32 waiting_lost_notes = 0;
    // ... by what the draw waited for: its vertex program, its pixel program, a texture's pixels, its pipeline.
    u64 waiting_cause[4] = {}, waiting_cause_before[4] = {};
    u32 frame_waiting_cause[4] = {};
    // HoldForDraws: the helpers' jobs for draws (translations and pipelines) handed over and done;
    // frames not shown because many of their draws were left out, and the waits for those jobs.
    std::atomic<u32> draw_jobs_queued{0}, draw_jobs_done{0};
    bool hide_frame = false;
    Timing::HiddenDrawRun hidden_draw_run;
    u32 frames_hidden = 0, draw_holds = 0, waiting_frame_notes = 0;
    double draw_hold_ms = 0;
    u32 frame_nothing = 0, frame_other = 0, frame_stand_in = 0;
    // The moment report (F8 with moment_report): the frame whose improvised parts are listed, the
    // first frame of the pictures kept (that frame and the ones after it), and the list itself.
    u64 moment_frame = 0, moment_first = 0;
    u32 moment_marks = 0; // DebugMoment::Marks() as last seen
    bool moment_due = false; // PresentAhead: the frame before this one has a picture to keep when it has run
    struct MomentCount {
        u32 count = 0, pass = 0;
        u64 target = 0;
    };
    std::map<std::string, MomentCount> moment_notes;
    // Health: each texture that reads as the stand-in, once in the log; totals for the periodic line.
    std::set<std::array<u64, 3>> health_white;
    u64 health_white_reads = 0, health_dispatches_left = 0;
    // The pictures before an F8 (moment_ring): the last frames at a small size, kept all the time.
    std::shared_ptr<std::vector<u8>> ring, ring_spare; // each kRingFrames pictures, 4 bytes a pixel, round and round
    std::vector<u64> ring_frames;                      // the frame each place of `ring` holds (0: none)
    u32 ring_next = 0;
    bool ring_due = false; // PresentAhead: the frame before this one left a small picture, kept when it has run
    bool ring_refused = false;      // no memory for the ring: not tried again
    bool moment_before_due = false; // F8: MomentBefore runs when the frame before the mark is in the ring
    std::string moment_draws;    // the reported frame's passes and draws, one line each
    bool moment_shifted = false; // DrawOne: the draw just recorded was shifted by DLSS
    s8 motion_depth_bias = 0;    // DrawOne: an object draw of the motion pass under DLSS's shift: +1 or -1, the
                                 // way its depth test lets nearer pixels pass (SetDrawState); 0 otherwise
    u32 frame_submits = 0;      // batches of commands sent to the card and waited for
    double frame_submit_ms = 0; // time spent sending them and waiting
    // gpu_times: where that time was spent, by the reason for waiting (State::wait_site, set by
    // WaitSite around the code that may wait): see kWaitSiteNames.
    u32 wait_site = 0;
    double frame_wait_ms[10] = {}, pace_wait_site_ms[10] = {};
    u32 frame_wait_count[10] = {};
    // gpu_times: the card's clock is read at the start and the end of every batch and wherever
    // the pass or the kind of work (draws / compute) changes; the time between two readings of a
    // batch goes to the pass the first one names.
    struct TimeMark {
        u32 pass;
        bool compute;
        u64 program = 0; // gpu_program_times: the compute program that runs from this reading to the next
        bool ring = false; // from this reading to the next: work of a compute ring (the game's particles)
    };
    // gpu_times: the card's time of the compute rings' work (sceGnmDingDong: the game's particles),
    // summed since ring_from_frame (the second card queue's step 0, 06/12/2026: how much of the
    // game's particle wait is the work itself, and how much is waiting behind the drawing).
    bool in_ring = false;
    double ring_ms = 0;
    // gpu_queue_census (the second card queue's step 0, 06/12/2026): per batch, what its ring part and
    // its drawing part read and write (offsets in the copy of the game's memory, [start, end)).
    struct CensusRange {
        u64 start, end;
    };
    struct CensusPart {
        std::vector<CensusRange> reads, writes, uploads; // uploads: the port's copies of the game's written pages
        bool overflow = false, unknown = false;
    };
    struct CensusBatch {
        u64 value = 0;          // its timeline value: on the card until the timeline reaches it
        u64 frame = 0;          // the frame it was recorded in
        std::vector<CensusRange> drawing_page_any, drawing_page_writes, drawing_chunk_any, drawing_chunk_writes;
        std::vector<CensusRange> drawing_page_program_writes, drawing_page_uploads;
        bool drawing_unknown = false;
    };
    bool census = false;
    CensusPart census_ring, census_drawing;
    CensusPart census_drawing_after; // drawing recorded after the batch's first ring work (it may read the ring's
                                     // output: the normal direction, not compared with that ring part)
    // The game's own order between the streams: the addresses each stream writes as labels and polls.
    std::unordered_set<u64> census_drawing_labels, census_ring_labels;
    u64 census_waits[4] = {}; // ring polls; ring polls of a drawing label; drawing polls; drawing polls of a ring label
    u64 census_kind[4] = {};  // ring parts meeting by page: the ring's program writes vs drawing reads or writes; the
                              // ring's reads vs drawing writes; the ring's uploads vs drawing reads or writes
    std::deque<CensusBatch> census_flying;
    u64 census_count[6] = {}; // ring parts; conflicting by page; by part; with an unknown side; overflowed; drawing batches
    u64 census_age[4] = {};   // page conflicts by the youngest conflicting drawing: its own batch, this frame, last frame, older
    std::vector<std::string> census_samples;
    u64 time_marks_dropped = 0; // readings left out because a batch had kTimeMarks already (an undercount)
    u64 ring_from_frame = 0;
    // gpu_program_times: per compute program, the card's time and dispatches since the last report
    std::unordered_map<u64, std::pair<double, u32>> program_time;
    std::unordered_map<u64, u32> program_names; // its name in the game's shader files (ProgramInfo::hash)
    u64 program_time_frames = 0;
    VkQueryPool time_pool = VK_NULL_HANDLE;
    std::vector<TimeMark> time_marks;                 // of the batch being recorded
    struct CardTrace {
        std::shared_ptr<Textures::Trace> texture;
        u32 query;
    };
    // The batches of commands. One is being recorded (`batch`; `commands` and `time_pool` are
    // its); the ones in `flying` were sent to the card without waiting (Flush), oldest first.
    struct Batch {
        VkCommandBuffer commands = VK_NULL_HANDLE;
        VkCommandBuffer sync = VK_NULL_HANDLE; // the memory copies that run in front of it
        VkFence fence = VK_NULL_HANDLE;
        VkQueryPool time_pool = VK_NULL_HANDLE;
        VkQueryPool texture_pool = VK_NULL_HANDLE;
        std::vector<CardTrace> card_textures;
        size_t card_pending = 0; // moment_report only
        std::vector<TimeMark> marks;
        std::vector<std::pair<u32, u64>> occlusion; // occlusion slots used and their query runs
        std::vector<std::array<u64, 3>> what; // its draws and dispatches (State::recorded), for LogStall
    };
    std::array<Batch, kBatches> batches;
    u32 batch = 0;
    // Occlusion queries (OcclusionDump). Every draw between a query's two dumps gets a slot of
    // the pool, from the slots of the batch being recorded (Batch::occlusion), which are reset
    // when the batch starts and read the next time it starts (its last run is over by then).
    // Once all the slots of a query are read, the sum is the query's count, handed to the game at
    // the query's next closing dump. A query is known by its block and its first draw (programs
    // and target): the game runs the same blocks twice a frame for different draws (the legacy
    // build found that mixing them makes the headlamps flicker).
    VkQueryPool occlusion_pool = VK_NULL_HANDLE;
    u32 occlusion_next = 0; // slots of the batch being recorded used so far
    struct OcclusionRun {   // one run of a query, from its opening dump
        u64 query = 0;      // its name, once its first draw is known
        u32 waiting = 0;    // slots not read yet
        u64 sum = 0;
        bool closed = false;
    };
    std::map<u64, OcclusionRun> occlusion_runs; // by run number
    u64 occlusion_run = 0;                      // the open run (0: none open)
    u64 occlusion_block = 0;                    // its block
    std::map<u64, std::pair<u64, u64>> occlusion_count; // per query: the run that gave its last count, the count
    u64 occlusion_queries = 0, occlusion_draws = 0, occlusion_visible = 0, occlusion_lost = 0; // for the log
    // WAIT_REG_MEM on a memory word: how many the walker reached, and how many were not met yet
    // (the PS4's GPU would have waited there for another thread of the game); for the log.
    u64 waits_seen = 0, waits_unmet = 0, waits_report_frame = 0, waits_timed_out = 0;
    u32 waits_logged = 0;
    double waits_ms = 0; // time the walker spent waiting for them (gpu_honor_waits)
    std::vector<u32> flying;
    u32 watched_word[2] = {};       // gpu_watch_word: the values last logged,
    u64 watched_frames[2] = {}, watched_nonzero[2] = {}; // and how often they were not zero
    bool dual_source_noted = false;  // the log line about two-colour blending in use: once
    bool dual_source_warned = false; // the warning about two-colour blending that cannot be done: once
    bool batch_must_finish = false; // the batch being recorded leaves something to read: wait for it
    bool batch_writes = false;      // the batch being recorded has a program that writes the game's memory
    // What the draws of the batch being recorded last set (the state the pipelines leave open,
    // the viewport and scissor, the pipeline): a draw repeats only what changes. All pipelines
    // leave the same state open, so what was set stays set from draw to draw.
    u32 set_state[16] = {};
    // What each dynamic state call of SetDrawState last set in this command buffer (the call's
    // values packed in words); valid while state_is_set.
    u32 set_values[kDrawStateValues] = {};
    bool scope_feedback = false; // a colour picture of the open scope is in the feedback-loop layout
    bool state_is_set = false, view_is_set = false;
    VkViewport set_viewport{};
    VkRect2D set_scissor{};
    VkPipeline set_pipeline = VK_NULL_HANDLE;
    PipelineKey set_key{}; // the key of set_pipeline
    // Over the pace's 50 frames, why the pipeline changed: 0 both programs, 1 only blending or the
    // write mask, 2 only the kind of primitive, 3 only the pictures' formats, 4 the rest (a new
    // batch...), 5 only the vertex program, 6 only the pixel program.
    u64 pace_bind_reasons[7] = {};
    // Batches that write the game's memory and were sent ahead (gpu_late_writes): the parts of
    // the flags buffer whose flagged pieces are still to be copied back to the game's pages
    // (CopyBack), and whether anything sent still has such writes to make. While it has, the
    // command stream's own writes, which tell the game "the GPU got this far", wait (WritesLate).
    std::vector<VkBufferCopy> late_flags;
    LateFlagLook late_flag_look;
    bool late_writes = false;
    u32 frame_late = 0;       // batches sent that way this frame
    u32 frame_late_met = 0;   // times a page the game wrote lay in a buffer such a batch writes
    u32 pace_late_met = 0, pace_stage_waits = 0; // the same over the pace's 50 frames; waits for room to stage
    // Over the pace's 50 frames: draws recorded, times the whole dynamic state was set again (about
    // 20 calls each), pipelines bound.
    u64 pace_recorded = 0, pace_state_sets = 0, pace_state_calls = 0, pace_pipeline_binds = 0;
    u32 frame_settles[2] = {}; // full waits asked for: by a copy of the command stream, by a call's end
    std::string batch_notes;        // gpu_times: what this frame's batches were
    u32 frame_ahead = 0;            // batches sent ahead this frame
    // The bytes of written pages on their way into the card's copy of the memory (SyncMemory).
    VkBuffer stage = VK_NULL_HANDLE;
    u8* stage_data = nullptr;
    u64 stage_used = 0;
    std::map<std::pair<u32, bool>, double> pass_time; // milliseconds this frame, by pass and kind
    std::vector<u32> pass_work[2];                    // draws [0] or dispatches [1] this frame, by pass
    std::map<u32, u32> pass_scopes;                   // times drawing into a set of pictures was started
    double frame_card_ms = 0;                         // the sum
    LARGE_INTEGER frame_start{};
    u64 total_draws = 0, total_frames = 0;
    u32 vertex_translated = 0, vertex_failed = 0, pixel_translated = 0, pixel_failed = 0;
    u32 pixel_from_records = 0; // of the pixel translations: taken from an earlier run (LoadPixelTranslation)
    u32 vertex_from_records = 0; // the same for vertex programs (LoadVertexTranslation)
    double translate_ms = 0;
    bool clip_warned = false;
    u64 first_scene_frame = 0, first_complete_frame = 0;
    ULONGLONG last_log = 0;

    // The pass being drawn: a run of draws into the same pictures. Numbered from 1 in each frame.
    u64 pass_signature = 0;
    u32 pass_number = 0;
    bool pass_is_scene = false;
    // DLSS (docs/dlss.md): the motion picture of this frame, a copy of the scene's depth taken when
    // the motion pass ended (the game clears its depth before the last pass), the last frame DLSS
    // ran in, how many frames it ran, and whether it was given up.
    Target* upscaler_motion = nullptr;
    u64 upscaler_motion_frame = 0;
    std::unique_ptr<Target> upscaler_depth;
    std::unique_ptr<Target> upscaler_output; // what DLSS makes, read by the game's last pass
    // dlss_steady_bloom: the running mean of the lit scene's squares (two pictures in turns: the one
    // written last is steady_index), its root, which the game's bloom reads (the third picture), and
    // the frame they were last brought up to date.
    // Two such chains: [0] for the bloom, [1] for the depth of field's half-size copy of the scene
    // (dlss_steady_focus), made later in the frame, after the lit scene got its see-through draws.
    SteadyBlend steady;
    bool steady_pictures_off = false;
    struct SteadyChain {
        std::array<std::unique_ptr<Target>, 3> mean;
        u32 index = 0;
        u64 frame = ~0ull;
        u64 source = 0; // the lit scene (its address) the mean of this frame was made from
    } steady_chain[2];
    // Draws over the scene at full size (UpscalerOverlay): the scene picture the last pass scales, a
    // depth picture of the full size for those draws, the frame the scene was written whole after
    // the motion pass (the anti-aliasing), the frame and answer of the per-frame decisions, and the
    // last frame in which a draw wrote depth.
    Target* upscaler_scene = nullptr;
    std::unique_ptr<Target> upscaler_overlay_depth;
    u64 upscaler_overlay_depth_frame = ~0ull;
    VkImage upscaler_overlay_depth_source = VK_NULL_HANDLE;
    u64 upscaler_overlay_depth_write = 0;
    u32 upscaler_overlay_depth_layer = 0;
    bool upscaler_overlay_depth_can_blit = false;
    u64 upscaler_resolve_frame = ~0ull;
    u64 upscaler_flat_frame = ~0ull;
    bool upscaler_flat = false;
    u64 upscaler_overlay_frame = ~0ull;
    bool upscaler_overlay_on = false;
    u64 upscaler_depth_written_frame = ~0ull;
    VkImageView upscaler_depth_view = VK_NULL_HANDLE;
    u64 upscaler_frame = 0;
    u64 upscaler_failed_frame = ~0ull; // the frame in which RunUpscaler last failed
    u64 upscaler_frames = 0;
    u64 upscaler_time = 0; // GetTickCount64 at the last frame DLSS ran
    Host::Upscaler::CameraSample upscaler_camera{};
    u64 upscaler_camera_frame = 0;
    u64 upscaler_camera_cut = 0; // retained until a successful temporal evaluation
    bool fg_camera_info_logged = false;
    Timing::DlssFailures upscaler_failures;
    u32 upscaler_returns = 0;  // times DLSS ran again after frames without it (logged, the first 100)
    Host::Upscaler::Kind upscaler = Host::Upscaler::Kind::Dlss;
    Target* fsr_native_colour = nullptr;
    u64 fsr_native_frame = ~0ull;
    u64 fsr_time_us = 0;
    // frame_generation (docs/dlss.md "Frame generation"): the last frame whose depth and motion the
    // kit took (FrameGenerationPrepare) and when; the HUD-less picture (the upscaler's picture before
    // the game draws its HUD over it, two in turns) and the frame it is of; the same as the window
    // shows it (its size, brightness and sharpening, FrameGenerationShow); the frame in which the
    // renderer let the card finish for the kit (AcquireTarget's `idle`).
    u64 fg_prepared_frame = ~0ull;
    u64 fg_time_us = 0;
    u64 fg_hudless_frame = ~0ull;
    u64 fg_idle_frame = ~0ull;
    std::array<std::unique_ptr<Target>, 2> fg_hudless;
    std::array<std::unique_ptr<Target>, 2> fg_hudless_window;
    bool fg_hudless_off = false; // the window's format cannot be such a picture: none is given
    bool upscaler_off = false;
    // DLSS tried again after it stopped (owner, 28/11/2026: "se for uma pequena falha e ele conseguir
    // ligar depois, ele tenta pelo menos?"): whether this stop may be tried again (the bridge did not
    // come up, or a run of frames failed; not a picture format DLSS cannot write), the tries so far
    // in the run, and when the next one is due (Log::Milliseconds).
    bool upscaler_retry = false;
    bool upscaler_restart = false; // the stop came from failed frames: a try stops NGX and starts it anew
    bool upscaler_trying = false;  // a try runs on its own thread (Host::Dlss::BeginTry)
    u32 upscaler_try_limit = 0;
    u32 upscaler_tries = 0;
    u64 upscaler_try_at = 0;
    // DLSS's jitter: the scene's depth (the one the motion pass draws with; its draws are the ones
    // shifted), this frame's shift in render pixels, the frame it is for, and the last frame in which
    // a draw was shifted.
    u64 upscaler_scene_depth = 0;
    s32 upscaler_texture_bias = 0; // for the shifted draws' samplers, in 1/256 of a mip level
    s32 sampler_bias = 0;      // the current draw's (PixelFor)
    float upscaler_jitter[2] = {};
    u64 upscaler_jitter_frame = ~0ull;
    u64 upscaler_jittered_frame = ~0ull;
    u32 upscaler_jittered_draws = 0; // in the frame upscaler_jittered_frame
    std::array<Target*, kMaxTargets> pass_colours{};
    Target* pass_depth = nullptr;
    // gpu_probe: one pixel of each picture a pass drew into, copied here when the pass ends.
    struct Probe {
        u32 pass;
        u32 draw; // 0: when the pass ended; else after this draw of the pass (gpu_trace_pass)
        u64 address;
        VkFormat format;
        u32 x, y;
        u32 swap; // the picture's component order in the game's memory (0 = as written)
    };
    std::vector<Probe> probes;
    struct ProbeLater { // gpu_probe_table: a record to log again when the frame ends
        u64 address;
        u32 pass, draw;
    };
    std::vector<ProbeLater> probe_later;
    std::vector<Gcn::BufferWords> vertex_words; // of the draw being looked at (VertexFor)
    std::vector<Target*> pass_reads; // the game's pictures the last draw read as textures
    VkBuffer probe_buffer = VK_NULL_HANDLE;
    const u8* probe_data = nullptr;
    // gpu_show_pass on a pass that only draws depth: the depth picture is copied here and saved.
    VkBuffer depth_copy = VK_NULL_HANDLE;
    const float* depth_copy_data = nullptr;
    u32 depth_copy_width = 0, depth_copy_height = 0, depth_copy_pass = 0;
    u64 depth_copy_size = 0;
    std::unique_ptr<Target> snapshot; // a picture as a pass left it, for showing
    u64 snapshot_frame = 0;
    u32 next_timed_save = 0; // gpu_save_every: the second from which the next picture is saved
    u64 timed_frame = 0;     // gpu_frame_at: the frame that second fell on (0 = not reached yet)
    // gpu_trace: what became of the pass's draws.
    std::string trace_pass;
    u32 trace_counts[8] = {};
    u64 trace_pixel = 0;
    u64 trace_vertex = 0;
};

// gpu_times: the processor's clock where the walker's parts are timed; 0 when not measuring, so the
// sums stay 0 and a draw does not pay about fifteen clock readings (task 45, 27/11/2026).
inline u64 Tick(const State& s) { return s.timing ? __rdtsc() : 0; }

// gpu_times: the reasons the walker waits for the card, for the pace report.
constexpr const char* kWaitSiteNames[10] = {"other", "frame end", "picture to the window", "a batch that could not go ahead",
                                            "end of a call", "a copy in the command stream", "copying back",
                                            "textures and views", "room for batches or bytes", "global store"};

// Marks the waits of the code in its scope as being for the given reason (the outermost one wins).
struct WaitSite {
    State& s;
    u32 before;
    WaitSite(State& state, u32 site) : s(state), before(state.wait_site) {
        if (s.wait_site == 0) {
            s.wait_site = site;
        }
    }
    ~WaitSite() { s.wait_site = before; }
};

void AddWait(State& s, double ms) {
    s.frame_submit_ms += ms;
    s.frame_wait_ms[s.wait_site] += ms;
    ++s.frame_wait_count[s.wait_site];
}

State& GetState() {
    static State* state = new State;
    return *state;
}

float F(u32 bits) { return std::bit_cast<float>(bits); }

bool Check(State& s, VkResult result, const char* what) {
    if (result == VK_SUCCESS) {
        return true;
    }
    LOG_ERROR(kLog, "%s: %s; the GPU view stops", what, Vk::ResultName(result));
    s.broken = true;
    return false;
}

u32 MemoryType(const Graphics& g, u32 allowed, VkMemoryPropertyFlags wanted) {
    for (u32 i = 0; i < g.memory.memoryTypeCount; ++i) {
        if (((allowed >> i) & 1) != 0 && (g.memory.memoryTypes[i].propertyFlags & wanted) == wanted) {
            return i;
        }
    }
    return ~0u;
}

VkImageAspectFlags AspectOf(const Target& target) {
    return target.depth ? VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT
                        : VK_IMAGE_ASPECT_COLOR_BIT;
}

// Only used before any of these handles have been handed to the command buffer or bindless table.
void DestroyUnusedImage(VkDevice device, VkImage image, VkDeviceMemory memory,
                        const std::vector<VkImageView>& views) {
    for (VkImageView view : views) {
        Vk::vkDestroyImageView(device, view, nullptr);
    }
    Vk::vkDestroyImage(device, image, nullptr);
    Vk::vkFreeMemory(device, memory, nullptr);
}

// The usage flags CreateTargetImage gives a picture's image (also told to DLSS Frame Generation).
VkImageUsageFlags TargetUsage(const Graphics& g, const Target& target) {
    VkImageUsageFlags usage = (target.depth ? VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT
                                            : VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_STORAGE_BIT) |
                              VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                              VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    if (!target.depth && g.feedback_loop) {
        usage |= VK_IMAGE_USAGE_ATTACHMENT_FEEDBACK_LOOP_BIT_EXT; // read by a draw that draws into it
    }
    return usage;
}

// The image, and a view of each layer, of a picture whose shape is filled in.
bool CreateTargetImage(State& s, Target* target, bool required = true) {
    const Graphics& g = *s.g;
    const auto check = [&](VkResult result, const char* what) {
        if (required) {
            return Check(s, result, what);
        }
        if (result != VK_SUCCESS) {
            LOG_WARN(kLog, "steady bloom and focus disabled: %s failed (%s)", what, Vk::ResultName(result));
        }
        return result == VK_SUCCESS;
    };
    VkImageCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    info.imageType = VK_IMAGE_TYPE_2D;
    info.format = target->format;
    info.extent = VkExtent3D{target->width, target->height, 1};
    info.mipLevels = target->levels;
    info.arrayLayers = target->layers;
    info.samples = VK_SAMPLE_COUNT_1_BIT;
    info.tiling = VK_IMAGE_TILING_OPTIMAL;
    info.usage = TargetUsage(g, *target);
    info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    std::vector<VkImageView> views;
    views.reserve(target->layers);
    VkImage image = VK_NULL_HANDLE;
    if (!check(Vk::vkCreateImage(g.device, &info, nullptr, &image), "vkCreateImage")) {
        return false;
    }
    VkMemoryRequirements needs{};
    Vk::vkGetImageMemoryRequirements(g.device, image, &needs);
    VkMemoryAllocateInfo allocate{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    allocate.allocationSize = needs.size;
    allocate.memoryTypeIndex = MemoryType(g, needs.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    VkDeviceMemory block = VK_NULL_HANDLE;
    const VkResult allocated = allocate.memoryTypeIndex == ~0u
        ? VK_ERROR_FEATURE_NOT_PRESENT : Vk::vkAllocateMemory(g.device, &allocate, nullptr, &block);
    if (!check(allocated, "image memory")) {
        DestroyUnusedImage(g.device, image, VK_NULL_HANDLE, views);
        return false;
    }
    if (!check(Vk::vkBindImageMemory(g.device, image, block, 0), "vkBindImageMemory")) {
        DestroyUnusedImage(g.device, image, block, views);
        return false;
    }
    for (u32 layer = 0; layer < target->layers; ++layer) {
        VkImageViewCreateInfo view{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        view.image = image;
        view.viewType = VK_IMAGE_VIEW_TYPE_2D;
        view.format = target->format;
        view.subresourceRange = VkImageSubresourceRange{AspectOf(*target), 0, 1, layer, 1};
        VkImageView made = VK_NULL_HANDLE;
        if (!check(Vk::vkCreateImageView(g.device, &view, nullptr, &made), "vkCreateImageView")) {
            DestroyUnusedImage(g.device, image, block, views);
            return false;
        }
        views.push_back(made);
    }
    target->image = image;
    target->image_memory = block;
    target->image_bytes = needs.size;
    s.target_bytes += needs.size;
    target->layer_views = std::move(views);
    // Batches may still use the old image's views. Future draws and dispatches get the new ones.
    target->written_views.clear();
    target->layout = VK_IMAGE_LAYOUT_UNDEFINED;
    target->fresh = true;
    return true;
}

// A buffer the CPU can read, kept mapped.
// A buffer the processor sees. `cpu_reads`: the processor reads what the card puts there, so its
// memory should be cached: reading the plain kind takes about a second for a full picture.
bool CreateHostBuffer(State& s, u64 size, VkBufferUsageFlags usage, VkBuffer* buffer, void** data,
                      bool cpu_reads = false) {
    const Graphics& g = *s.g;
    VkBufferCreateInfo info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    info.size = size;
    info.usage = usage;
    info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    if (!Check(s, Vk::vkCreateBuffer(g.device, &info, nullptr, buffer), "vkCreateBuffer")) {
        return false;
    }
    VkMemoryRequirements needs{};
    Vk::vkGetBufferMemoryRequirements(g.device, *buffer, &needs);
    VkMemoryAllocateInfo allocate{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    allocate.allocationSize = needs.size;
    constexpr VkMemoryPropertyFlags kSeen = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    allocate.memoryTypeIndex =
        cpu_reads ? MemoryType(g, needs.memoryTypeBits, kSeen | VK_MEMORY_PROPERTY_HOST_CACHED_BIT) : ~0u;
    if (allocate.memoryTypeIndex == ~0u) {
        allocate.memoryTypeIndex = MemoryType(g, needs.memoryTypeBits, kSeen);
    }
    VkDeviceMemory block = VK_NULL_HANDLE;
    return Check(s, Vk::vkAllocateMemory(g.device, &allocate, nullptr, &block), "buffer memory") &&
           Check(s, Vk::vkBindBufferMemory(g.device, *buffer, block, 0), "vkBindBufferMemory") &&
           Check(s, Vk::vkMapMemory(g.device, block, 0, VK_WHOLE_SIZE, 0, data), "vkMapMemory");
}

// gpu_pipeline_stats (a measuring aid): what the driver's compiled version of a compute program
// uses, as the driver words it (on NVIDIA: registers per thread, shared memory, ...), in the log.
void LogPipelineStats(VkDevice device, VkPipeline pipeline, u64 address) {
    if (pipeline == VK_NULL_HANDLE || Vk::vkGetPipelineExecutablePropertiesKHR == nullptr ||
        Vk::vkGetPipelineExecutableStatisticsKHR == nullptr) {
        return;
    }
    VkPipelineInfoKHR info{VK_STRUCTURE_TYPE_PIPELINE_INFO_KHR};
    info.pipeline = pipeline;
    u32 count = 0;
    Vk::vkGetPipelineExecutablePropertiesKHR(device, &info, &count, nullptr);
    for (u32 n = 0; n < count && n < 4; ++n) {
        VkPipelineExecutableInfoKHR which{VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_INFO_KHR};
        which.pipeline = pipeline;
        which.executableIndex = n;
        u32 stats = 0;
        Vk::vkGetPipelineExecutableStatisticsKHR(device, &which, &stats, nullptr);
        std::vector<VkPipelineExecutableStatisticKHR> list(stats, {VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_STATISTIC_KHR});
        Vk::vkGetPipelineExecutableStatisticsKHR(device, &which, &stats, list.data());
        std::string text;
        for (const VkPipelineExecutableStatisticKHR& stat : list) {
            char value[48];
            switch (stat.format) {
            case VK_PIPELINE_EXECUTABLE_STATISTIC_FORMAT_BOOL32_KHR:
                std::snprintf(value, sizeof(value), "%s", stat.value.b32 ? "yes" : "no");
                break;
            case VK_PIPELINE_EXECUTABLE_STATISTIC_FORMAT_INT64_KHR:
                std::snprintf(value, sizeof(value), "%lld", static_cast<long long>(stat.value.i64));
                break;
            case VK_PIPELINE_EXECUTABLE_STATISTIC_FORMAT_UINT64_KHR:
                std::snprintf(value, sizeof(value), "%llu", static_cast<unsigned long long>(stat.value.u64));
                break;
            default:
                std::snprintf(value, sizeof(value), "%g", stat.value.f64);
                break;
            }
            text += text.empty() ? "" : "; ";
            text += stat.name;
            text += " ";
            text += value;
        }
        LOG_INFO(kLog, "compute program %#llx, compiled part %u: %s", address, n, text.c_str());
    }
}

// gpu_spirv_override (test runs): a compute program's SPIR-V taken from
// local\captures\spirv-override\cs_<address>.spv when that file exists, instead of the
// translation (to time a changed module, e.g. one spirv-opt went over, without a new translator).
void OverrideSpirv(u64 address, std::vector<u32>* words) {
    if (!Config::Get().gpu_spirv_override) {
        return;
    }
    // cs_<address>_<words of the translation>.spv first (one variant of the program), else cs_<address>.spv.
    wchar_t name[96];
    std::swprintf(name, std::size(name), L"\\local\\captures\\spirv-override\\cs_%llx_%zu.spv", address, words->size());
    HANDLE file = CreateFileW((Config::Get().root_dir + name).c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                              OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        std::swprintf(name, std::size(name), L"\\local\\captures\\spirv-override\\cs_%llx.spv", address);
        file = CreateFileW((Config::Get().root_dir + name).c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    }
    if (file == INVALID_HANDLE_VALUE) {
        return;
    }
    LARGE_INTEGER size{};
    std::vector<u32> taken;
    if (GetFileSizeEx(file, &size) && size.QuadPart > 20 && size.QuadPart % 4 == 0 && size.QuadPart < (64 << 20)) {
        taken.resize(static_cast<size_t>(size.QuadPart / 4));
        DWORD read = 0;
        if (!ReadFile(file, taken.data(), static_cast<DWORD>(size.QuadPart), &read, nullptr) || read != size.QuadPart) {
            taken.clear();
        }
    }
    CloseHandle(file);
    if (!taken.empty() && taken[0] == 0x07230203u) {
        LOG_INFO(kLog, "compute program %#llx: its SPIR-V is taken from spirv-override (%zu words instead of %zu)",
                 address, taken.size(), words->size());
        *words = std::move(taken);
    }
}

VkShaderModule CreateModule(State& s, const std::vector<u32>& words) {
    VkShaderModuleCreateInfo info{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    info.codeSize = words.size() * sizeof(u32);
    info.pCode = words.data();
    VkShaderModule module = VK_NULL_HANDLE;
    const VkResult result = Vk::vkCreateShaderModule(s.g->device, &info, nullptr, &module);
    if (result != VK_SUCCESS) {
        LOG_WARN(kLog, "vkCreateShaderModule: %s", Vk::ResultName(result));
        return VK_NULL_HANDLE;
    }
    return module;
}

// The stand-in pixel program, for draws whose own pixel program is not translated: a grey that
// says how much the surface faces the viewer, fading to a haze colour with distance. The
// surface's direction comes from how the view-space position changes from pixel to pixel, so it
// needs nothing from the vertex program but the position.
// A program with loops whose flow could not be laid out as structured loops: logged once.
void NoteFlow(u64 address, const std::string& flow_fallback) {
    static std::set<u64> logged;
    if (!flow_fallback.empty() && logged.insert(address).second) {
        LOG_WARN(kLog, "program %#llx: its flow stays one switch in a loop (%s)", address, flow_fallback.c_str());
    }
}

std::vector<u32> BuildStandInProgram() {
    using Spirv::Id;
    Spirv::Module m;
    const Id t_void = m.Void(), t_float = m.Float();
    const Id t_vec3 = m.Vector(t_float, 3), t_vec4 = m.Vector(t_float, 4);
    const Id coord_in = m.Global(t_vec4, spv::StorageClassInput);
    m.Decorate(coord_in, spv::DecorationBuiltIn, {spv::BuiltInFragCoord});
    const Id colour_out = m.Global(t_vec4, spv::StorageClassOutput);
    m.Decorate(colour_out, spv::DecorationLocation, {0});

    const Id main = m.BeginFunction(t_void);
    const auto f = [&](spv::Op op, Id a, Id b) { return m.Op(op, t_float, {a, b}); };
    const Id coord = m.Load(t_vec4, coord_in);
    const Id x = m.Op(spv::OpCompositeExtract, t_float, {coord, 0});
    const Id y = m.Op(spv::OpCompositeExtract, t_float, {coord, 1});
    const Id distance = f(spv::OpFDiv, m.ConstF(1.0f), m.Op(spv::OpCompositeExtract, t_float, {coord, 3}));
    // View space, for a view about 53 degrees tall (the same guess as the CPU picture).
    const Id scale = f(spv::OpFDiv, distance, m.ConstF(static_cast<float>(kHeight)));
    const Id view = m.Op(spv::OpCompositeConstruct, t_vec3,
                         {f(spv::OpFMul, f(spv::OpFSub, x, m.ConstF(kWidth * 0.5f)), scale),
                          f(spv::OpFMul, f(spv::OpFSub, y, m.ConstF(kHeight * 0.5f)), scale), distance});
    const Id normal = m.Ext(GLSLstd450Cross, t_vec3,
                            {m.Op(spv::OpDPdx, t_vec3, {view}), m.Op(spv::OpDPdy, t_vec3, {view})});
    const Id cosine = m.Op(spv::OpDot, t_float, {m.Ext(GLSLstd450Normalize, t_vec3, {normal}),
                                                 m.Ext(GLSLstd450Normalize, t_vec3, {view})});
    const Id facing = m.Ext(GLSLstd450NClamp, t_float,
                            {m.Ext(GLSLstd450FAbs, t_float, {cosine}), m.ConstF(0.0f), m.ConstF(1.0f)});
    // The game's unit is the centimetre: the haze becomes visible some tens of metres away.
    const Id fade = m.Ext(GLSLstd450Exp, t_float,
                          {f(spv::OpFDiv, m.Op(spv::OpFNegate, t_float, {distance}), m.ConstF(6000.0f))});
    const Id haze = f(spv::OpFMul, m.ConstF(0.6f), f(spv::OpFSub, m.ConstF(1.0f), fade));
    const Id grey = f(spv::OpFAdd, m.ConstF(45.0f / 255.0f), f(spv::OpFMul, m.ConstF(190.0f / 255.0f), facing));
    const Id far_colour = m.ConstComposite(t_vec3, {m.ConstF(150.0f / 255.0f), m.ConstF(170.0f / 255.0f),
                                                    m.ConstF(200.0f / 255.0f)});
    const Id mixed = m.Ext(GLSLstd450FMix, t_vec3,
                           {m.Op(spv::OpCompositeConstruct, t_vec3, {grey, grey, grey}), far_colour,
                            m.Op(spv::OpCompositeConstruct, t_vec3, {haze, haze, haze})});
    m.Store(colour_out, m.Op(spv::OpCompositeConstruct, t_vec4, {mixed, m.ConstF(1.0f)}));
    m.Do(spv::OpReturn, {});
    m.EndFunction();
    m.EntryPoint(spv::ExecutionModelFragment, main, "main");
    m.ExecutionMode(main, spv::ExecutionModeOriginUpperLeft);
    return m.Assemble();
}

// Indirect draws of quads (DrawOne): the card has no quads, and only it knows how many there are.
// This program, run just before such a draw, writes the arguments of an indexed draw of triangles
// into the scratch buffer (set 0, binding 5) and, for a draw with an index buffer, the triangle
// indices too: quad q's indices a b c d become a b c, a c d. Without an index buffer the draw uses
// the fixed pattern of State::quad_pattern. Push constants, in words:
//   0 where the game's arguments are (a word of the card's copy of the memory, binding 0)
//   1 0: no index buffer; 2 or 4: bytes per index
//   2 where the game's indices are (a byte of the copy)
//   3 where the new arguments go, 4 where the new indices go (words of the scratch buffer)
//   5 the most quads that fit
// One thread per quad, 64 a group; thread 0 writes the arguments.
std::vector<u32> BuildQuadProgram() {
    using Spirv::Id;
    Spirv::Module m;
    const Id t_void = m.Void(), t_uint = m.Uint(), t_bool = m.Bool();
    const Id t_uvec3 = m.Vector(t_uint, 3);
    const Id words = m.RuntimeArray(t_uint);
    m.Decorate(words, spv::DecorationArrayStride, {4});
    const Id block = m.Struct({words});
    m.Decorate(block, spv::DecorationBlock);
    m.MemberDecorate(block, 0, spv::DecorationOffset, {0});
    const auto buffer = [&](u32 binding) {
        const Id id = m.Global(block, spv::StorageClassStorageBuffer);
        m.Decorate(id, spv::DecorationDescriptorSet, {0});
        m.Decorate(id, spv::DecorationBinding, {binding});
        return id;
    };
    const Id card = buffer(0), scratch = buffer(5);
    const Id constants_type = m.Struct({t_uint, t_uint, t_uint, t_uint, t_uint, t_uint});
    m.Decorate(constants_type, spv::DecorationBlock);
    for (u32 n = 0; n < 6; ++n) {
        m.MemberDecorate(constants_type, n, spv::DecorationOffset, {4 * n});
    }
    const Id constants = m.Global(constants_type, spv::StorageClassPushConstant);
    const Id id_in = m.Global(t_uvec3, spv::StorageClassInput);
    m.Decorate(id_in, spv::DecorationBuiltIn, {spv::BuiltInGlobalInvocationId});
    const Id word_pointer = m.Pointer(spv::StorageClassStorageBuffer, t_uint);
    const Id constant_pointer = m.Pointer(spv::StorageClassPushConstant, t_uint);

    const Id main = m.BeginFunction(t_void);
    Id c[6];
    for (u32 n = 0; n < 6; ++n) {
        c[n] = m.Load(t_uint, m.Op(spv::OpAccessChain, constant_pointer, {constants, m.ConstU(n)}));
    }
    const auto u = [&](spv::Op op, Id a, Id b) { return m.Op(op, t_uint, {a, b}); };
    const auto card_word = [&](Id index) {
        return m.Load(t_uint, m.Op(spv::OpAccessChain, word_pointer, {card, m.ConstU(0), index}));
    };
    const auto put = [&](Id index, Id value) {
        m.Store(m.Op(spv::OpAccessChain, word_pointer, {scratch, m.ConstU(0), index}), value);
    };
    const Id q = m.Op(spv::OpCompositeExtract, t_uint, {m.Load(t_uvec3, id_in), 0});
    const Id indexed = m.Op(spv::OpINotEqual, t_bool, {c[1], m.ConstU(0)});
    // The game's arguments: vertex (or index) count, instances, first index, base vertex (with an
    // index buffer) or first vertex, and first instance.
    Id arg[5];
    for (u32 n = 0; n < 5; ++n) {
        arg[n] = card_word(u(spv::OpIAdd, c[0], m.ConstU(n)));
    }
    const Id quads = m.Ext(GLSLstd450UMin, t_uint, {u(spv::OpShiftRightLogical, arg[0], m.ConstU(2)), c[5]});
    const Id first_done = m.NewId(), first_write = m.NewId();
    const Id is_first = m.Op(spv::OpIEqual, t_bool, {q, m.ConstU(0)});
    m.Do(spv::OpSelectionMerge, {first_done, 0});
    m.Do(spv::OpBranchConditional, {is_first, first_write, first_done});
    m.Label(first_write);
    // VkDrawIndexedIndirectCommand: index count, instances, first index, vertex offset, first instance.
    put(c[3], u(spv::OpIMul, quads, m.ConstU(6)));
    put(u(spv::OpIAdd, c[3], m.ConstU(1)), arg[1]);
    put(u(spv::OpIAdd, c[3], m.ConstU(2)), m.Op(spv::OpSelect, t_uint, {indexed, c[4], m.ConstU(0)}));
    put(u(spv::OpIAdd, c[3], m.ConstU(3)), m.Op(spv::OpSelect, t_uint, {indexed, arg[3], arg[2]}));
    put(u(spv::OpIAdd, c[3], m.ConstU(4)), m.Op(spv::OpSelect, t_uint, {indexed, arg[4], arg[3]}));
    m.Do(spv::OpBranch, {first_done});
    m.Label(first_done);
    const Id expand = m.NewId(), done = m.NewId();
    const Id mine = m.Op(spv::OpLogicalAnd, t_bool, {indexed, m.Op(spv::OpULessThan, t_bool, {q, quads})});
    m.Do(spv::OpSelectionMerge, {done, 0});
    m.Do(spv::OpBranchConditional, {mine, expand, done});
    m.Label(expand);
    Id corner[4];
    for (u32 k = 0; k < 4; ++k) {
        // Index number first + 4q + k, at its byte in the copy; a 16-bit one is half a word.
        const Id number = u(spv::OpIAdd, arg[2], u(spv::OpIAdd, u(spv::OpIMul, q, m.ConstU(4)), m.ConstU(k)));
        const Id byte = u(spv::OpIAdd, c[2], u(spv::OpIMul, number, c[1]));
        const Id word = card_word(u(spv::OpShiftRightLogical, byte, m.ConstU(2)));
        const Id half = u(spv::OpBitwiseAnd, u(spv::OpShiftRightLogical, word, u(spv::OpShiftLeftLogical,
                          u(spv::OpBitwiseAnd, byte, m.ConstU(2)), m.ConstU(3))), m.ConstU(0xFFFF));
        corner[k] = m.Op(spv::OpSelect, t_uint, {m.Op(spv::OpIEqual, t_bool, {c[1], m.ConstU(2)}), half, word});
    }
    const Id out = u(spv::OpIAdd, c[4], u(spv::OpIMul, q, m.ConstU(6)));
    const u32 order[6] = {0, 1, 2, 0, 2, 3};
    for (u32 n = 0; n < 6; ++n) {
        put(u(spv::OpIAdd, out, m.ConstU(n)), corner[order[n]]);
    }
    m.Do(spv::OpBranch, {done});
    m.Label(done);
    m.Do(spv::OpReturn, {});
    m.EndFunction();
    m.EntryPoint(spv::ExecutionModelGLCompute, main, "main");
    m.ExecutionMode(main, spv::ExecutionModeLocalSize, {64, 1, 1});
    return m.Assemble();
}

// The card's own copy back (gpu_copy_back_on_card): one group of 256 threads per 16 KiB piece of
// the game's memory, from `first` on (push constants: first piece, pieces). In a piece whose
// flag a compute program set (binding 3), the 64-byte lines whose byte it set
// (binding 4) are copied from the card's copy (set 0, binding 0) to the game's pages (binding 2);
// the flags and bytes are cleared afterwards by the batch itself.
std::vector<u32> BuildCopyBackProgram() {
    using Spirv::Id;
    Spirv::Module m;
    const Id t_void = m.Void(), t_uint = m.Uint(), t_bool = m.Bool();
    const Id t_uvec3 = m.Vector(t_uint, 3);
    const Id words = m.RuntimeArray(t_uint);
    m.Decorate(words, spv::DecorationArrayStride, {4});
    const Id block = m.Struct({words});
    m.Decorate(block, spv::DecorationBlock);
    m.MemberDecorate(block, 0, spv::DecorationOffset, {0});
    const auto buffer = [&](u32 binding) {
        const Id id = m.Global(block, spv::StorageClassStorageBuffer);
        m.Decorate(id, spv::DecorationDescriptorSet, {0});
        m.Decorate(id, spv::DecorationBinding, {binding});
        return id;
    };
    const Id card = buffer(0), game = buffer(2), flags = buffer(3), lines = buffer(4); // lines read as words
    const Id constants_type = m.Struct({t_uint, t_uint});
    m.Decorate(constants_type, spv::DecorationBlock);
    m.MemberDecorate(constants_type, 0, spv::DecorationOffset, {0});
    m.MemberDecorate(constants_type, 1, spv::DecorationOffset, {4});
    const Id constants = m.Global(constants_type, spv::StorageClassPushConstant);
    const Id group_in = m.Global(t_uvec3, spv::StorageClassInput);
    m.Decorate(group_in, spv::DecorationBuiltIn, {spv::BuiltInWorkgroupId});
    const Id thread_in = m.Global(t_uvec3, spv::StorageClassInput);
    m.Decorate(thread_in, spv::DecorationBuiltIn, {spv::BuiltInLocalInvocationId});
    const Id word_pointer = m.Pointer(spv::StorageClassStorageBuffer, t_uint);
    const Id constant_pointer = m.Pointer(spv::StorageClassPushConstant, t_uint);

    const Id main = m.BeginFunction(t_void);
    const Id first = m.Load(t_uint, m.Op(spv::OpAccessChain, constant_pointer, {constants, m.ConstU(0)}));
    const Id count = m.Load(t_uint, m.Op(spv::OpAccessChain, constant_pointer, {constants, m.ConstU(1)}));
    const Id group = m.Op(spv::OpCompositeExtract, t_uint, {m.Load(t_uvec3, group_in), 0});
    const Id thread = m.Op(spv::OpCompositeExtract, t_uint, {m.Load(t_uvec3, thread_in), 0});
    const Id piece = m.Op(spv::OpIAdd, t_uint, {first, group});
    const Id in_range = m.Op(spv::OpULessThan, t_bool, {group, count});
    const Id check = m.NewId(), copy = m.NewId(), done = m.NewId();
    m.Do(spv::OpSelectionMerge, {done, 0});
    m.Do(spv::OpBranchConditional, {in_range, check, done});
    m.Label(check);
    const Id flag = m.Load(t_uint, m.Op(spv::OpAccessChain, word_pointer, {flags, m.ConstU(0), piece}));
    const Id inner_done = m.NewId();
    const Id flagged = m.Op(spv::OpINotEqual, t_bool, {flag, m.ConstU(0)});
    m.Do(spv::OpSelectionMerge, {inner_done, 0});
    m.Do(spv::OpBranchConditional, {flagged, copy, inner_done});
    m.Label(copy);
    // Thread t takes the words t, t + 256, ... of the piece, so that neighbouring threads touch
    // neighbouring words (the writes cross the bus to the game's pages: they have to come in
    // whole runs); each word goes if the byte of its line is set.
    static_assert(Gcn::kWrittenPieceWords == 16 * 256 && Gcn::kWrittenLineWords == 16);
    const Id base = m.Op(spv::OpIAdd, t_uint,
                         {m.Op(spv::OpIMul, t_uint, {piece, m.ConstU(Gcn::kWrittenPieceWords)}), thread});
    // The line of word t + 256k is 16k + t / 16; its byte is in word (piece * 64 + 4k + t / 64)
    // of the line bytes, at bit 8 * (t / 16 % 4).
    const Id lines_base = m.Op(spv::OpIAdd, t_uint,
                               {m.Op(spv::OpIMul, t_uint, {piece, m.ConstU(64)}),
                                m.Op(spv::OpShiftRightLogical, t_uint, {thread, m.ConstU(6)})});
    const Id shift = m.Op(spv::OpShiftLeftLogical, t_uint,
                          {m.Op(spv::OpBitwiseAnd, t_uint,
                                {m.Op(spv::OpShiftRightLogical, t_uint, {thread, m.ConstU(4)}), m.ConstU(3)}),
                           m.ConstU(3)});
    for (u32 k = 0; k < Gcn::kWrittenPieceWords / 256; ++k) {
        const Id four = m.Load(t_uint, m.Op(spv::OpAccessChain, word_pointer,
                                            {lines, m.ConstU(0), m.Op(spv::OpIAdd, t_uint, {lines_base, m.ConstU(4 * k)})}));
        const Id byte = m.Op(spv::OpBitwiseAnd, t_uint,
                             {m.Op(spv::OpShiftRightLogical, t_uint, {four, shift}), m.ConstU(0xFF)});
        const Id line_written = m.Op(spv::OpINotEqual, t_bool, {byte, m.ConstU(0)});
        const Id word_copy = m.NewId(), word_done = m.NewId();
        m.Do(spv::OpSelectionMerge, {word_done, 0});
        m.Do(spv::OpBranchConditional, {line_written, word_copy, word_done});
        m.Label(word_copy);
        const Id index = m.Op(spv::OpIAdd, t_uint, {base, m.ConstU(256 * k)});
        const Id word = m.Load(t_uint, m.Op(spv::OpAccessChain, word_pointer, {card, m.ConstU(0), index}));
        m.Store(m.Op(spv::OpAccessChain, word_pointer, {game, m.ConstU(0), index}), word);
        m.Do(spv::OpBranch, {word_done});
        m.Label(word_done);
    }
    m.Do(spv::OpBranch, {inner_done});
    m.Label(inner_done);
    m.Do(spv::OpBranch, {done});
    m.Label(done);
    m.Do(spv::OpReturn, {});
    m.EndFunction();
    m.EntryPoint(spv::ExecutionModelGLCompute, main, "main");
    m.ExecutionMode(main, spv::ExecutionModeLocalSize, {256, 1, 1});
    return m.Assemble();
}

// gpu_card_textures: one level (one layer) of a texture put into row order on the card. Thread
// (x, y) copies element (x, y) from the game's memory as the card holds it (set 0, binding 0) to
// the de-tiling buffer (binding 6), in rows of `columns` elements. The push constants: the
// level's first word in the game's memory, the first word to write, columns, rows, the columns
// the level is stored with, words an element (1, 2 or 4) and the arrangement (0 rows, 1 the 8x8
// tiles of arrangement 13: element (x, y) of a tile lies at the interleaved bits of x and y).
std::vector<u32> BuildDetileProgram() {
    using Spirv::Id;
    Spirv::Module m;
    const Id t_void = m.Void(), t_uint = m.Uint(), t_bool = m.Bool();
    const Id t_uvec3 = m.Vector(t_uint, 3);
    const Id words = m.RuntimeArray(t_uint);
    m.Decorate(words, spv::DecorationArrayStride, {4});
    const Id block = m.Struct({words});
    m.Decorate(block, spv::DecorationBlock);
    m.MemberDecorate(block, 0, spv::DecorationOffset, {0});
    const auto buffer = [&](u32 binding) {
        const Id id = m.Global(block, spv::StorageClassStorageBuffer);
        m.Decorate(id, spv::DecorationDescriptorSet, {0});
        m.Decorate(id, spv::DecorationBinding, {binding});
        return id;
    };
    const Id card = buffer(0), out = buffer(6);
    const Id constants_type = m.Struct({t_uint, t_uint, t_uint, t_uint, t_uint, t_uint, t_uint});
    m.Decorate(constants_type, spv::DecorationBlock);
    for (u32 n = 0; n < 7; ++n) {
        m.MemberDecorate(constants_type, n, spv::DecorationOffset, {4 * n});
    }
    const Id constants = m.Global(constants_type, spv::StorageClassPushConstant);
    const Id global_in = m.Global(t_uvec3, spv::StorageClassInput);
    m.Decorate(global_in, spv::DecorationBuiltIn, {spv::BuiltInGlobalInvocationId});
    const Id word_pointer = m.Pointer(spv::StorageClassStorageBuffer, t_uint);
    const Id constant_pointer = m.Pointer(spv::StorageClassPushConstant, t_uint);

    const Id main = m.BeginFunction(t_void);
    const auto constant = [&](u32 n) {
        return m.Load(t_uint, m.Op(spv::OpAccessChain, constant_pointer, {constants, m.ConstU(n)}));
    };
    const Id source = constant(0), target = constant(1), columns = constant(2), rows = constant(3);
    const Id stored = constant(4), element_words = constant(5), tiled = constant(6);
    const Id id = m.Load(t_uvec3, global_in);
    const Id x = m.Op(spv::OpCompositeExtract, t_uint, {id, 0});
    const Id y = m.Op(spv::OpCompositeExtract, t_uint, {id, 1});
    const auto op = [&](spv::Op code, Id a, Id b) { return m.Op(code, t_uint, {a, b}); };
    const Id inside_x = m.Op(spv::OpULessThan, t_bool, {x, columns});
    const Id inside_y = m.Op(spv::OpULessThan, t_bool, {y, rows});
    const Id in_range = m.Op(spv::OpLogicalAnd, t_bool, {inside_x, inside_y});
    const Id copy = m.NewId(), done = m.NewId();
    m.Do(spv::OpSelectionMerge, {done, 0});
    m.Do(spv::OpBranchConditional, {in_range, copy, done});
    m.Label(copy);
    const Id row_index = op(spv::OpIAdd, op(spv::OpIMul, y, stored), x);
    const auto bit = [&](Id v, u32 from, u32 to) { // bit `from` of v moved to bit `to`
        const Id one = op(spv::OpBitwiseAnd, op(spv::OpShiftRightLogical, v, m.ConstU(from)), m.ConstU(1));
        return op(spv::OpShiftLeftLogical, one, m.ConstU(to));
    };
    Id inside = bit(x, 0, 0);
    inside = op(spv::OpBitwiseOr, inside, bit(y, 0, 1));
    inside = op(spv::OpBitwiseOr, inside, bit(x, 1, 2));
    inside = op(spv::OpBitwiseOr, inside, bit(y, 1, 3));
    inside = op(spv::OpBitwiseOr, inside, bit(x, 2, 4));
    inside = op(spv::OpBitwiseOr, inside, bit(y, 2, 5));
    const Id tile = op(spv::OpIAdd, op(spv::OpIMul, op(spv::OpShiftRightLogical, y, m.ConstU(3)),
                                       op(spv::OpShiftRightLogical, stored, m.ConstU(3))),
                       op(spv::OpShiftRightLogical, x, m.ConstU(3)));
    const Id tile_index = op(spv::OpIAdd, op(spv::OpIMul, tile, m.ConstU(64)), inside);
    const Id is_tiled = m.Op(spv::OpINotEqual, t_bool, {tiled, m.ConstU(0)});
    const Id index = m.Op(spv::OpSelect, t_uint, {is_tiled, tile_index, row_index});
    const Id from = op(spv::OpIAdd, source, op(spv::OpIMul, index, element_words));
    const Id to = op(spv::OpIAdd, target,
                     op(spv::OpIMul, op(spv::OpIAdd, op(spv::OpIMul, y, columns), x), element_words));
    for (u32 k = 0; k < 4; ++k) {
        const Id word_copy = m.NewId(), word_done = m.NewId();
        const Id wanted = m.Op(spv::OpULessThan, t_bool, {m.ConstU(k), element_words});
        m.Do(spv::OpSelectionMerge, {word_done, 0});
        m.Do(spv::OpBranchConditional, {wanted, word_copy, word_done});
        m.Label(word_copy);
        const Id value = m.Load(t_uint, m.Op(spv::OpAccessChain, word_pointer,
                                             {card, m.ConstU(0), op(spv::OpIAdd, from, m.ConstU(k))}));
        m.Store(m.Op(spv::OpAccessChain, word_pointer, {out, m.ConstU(0), op(spv::OpIAdd, to, m.ConstU(k))}),
                value);
        m.Do(spv::OpBranch, {word_done});
        m.Label(word_done);
    }
    m.Do(spv::OpBranch, {done});
    m.Label(done);
    m.Do(spv::OpReturn, {});
    m.EndFunction();
    m.EntryPoint(spv::ExecutionModelGLCompute, main, "main");
    m.ExecutionMode(main, spv::ExecutionModeLocalSize, {8, 8, 1});
    return m.Assemble();
}

// Where the line bytes of the pieces whose flags start at this byte of the flags are: a piece
// (one flag word) has 256 lines, one byte each.
u64 LineBytesAt(u64 flag_byte) {
    return 64 * flag_byte;
}

// ---- gpu_record_thread: the draws' own commands recorded by a helper thread ----
// A draw's commands (its dynamic state, viewport and scissor, constants, pipeline, index buffer, the
// draw and its occlusion query) are written as small notes into a slot of a ring, and replayed into
// the batch's command buffer in order: by a helper thread, or with gpu_record_thread=0 by the walker
// itself as soon as the draw's notes are complete (the same notes and the same replay either way).
// Everything else the walker records into the batch's command buffer goes through Direct(), which
// first waits until every note left has been replayed. Each slot names the command buffer it is for.
enum RecordOp : u32 {
    kRecEnd, kRecDepthTest, kRecDepthWrite, kRecDepthCompare, kRecStencilTest, kRecStencilOp,
    kRecStencilCompareMask, kRecStencilWriteMask, kRecStencilReference, kRecCull, kRecFrontFace,
    kRecDepthBiasOn, kRecDepthBias, kRecBlendConstants, kRecFeedback, kRecDepthBoundsOn, kRecDepthBounds,
    kRecViewport, kRecScissor, kRecPush, kRecPipeline, kRecIndex, kRecDrawIndexed, kRecDraw,
    kRecDrawIndexedIndirect, kRecDrawIndirect, kRecBeginQuery, kRecEndQuery,
};
struct RecStencilOp {
    VkStencilFaceFlags face;
    VkStencilOp fail, pass, depth_fail;
    VkCompareOp compare;
};
struct RecStencilValue {
    VkStencilFaceFlags face;
    u32 value;
};
struct RecIndex {
    VkBuffer buffer;
    VkDeviceSize offset;
    VkIndexType type;
};
struct RecDrawIndexed {
    u32 count, instances, first;
    s32 vertex_offset;
};
struct RecDraw {
    u32 count, instances, first;
};
struct RecIndirect {
    VkBuffer buffer;
    VkDeviceSize offset;
    u32 count, stride;
};
struct RecQuery {
    VkQueryPool pool;
    u32 slot;
    VkQueryControlFlags flags;
};
struct RecPush {
    VkPipelineLayout layout;
    u32 bytes; // followed by the bytes
};

constexpr u32 kRecordSlotBytes = 1024; // a draw's notes fit in one (about 350 bytes)
constexpr u64 kRecordSlots = 1ull << 12;

// As with the memory asker's notes (AskNote): each slot and each thread's count on cache lines of
// their own, and the walker reads the helper's count only when the ring looks full.
struct alignas(64) RecordSlot {
    u64 words[kRecordSlotBytes / 8];
};
struct Recorder {
    std::vector<RecordSlot> ring = std::vector<RecordSlot>(kRecordSlots);
    bool started = false;
    alignas(64) std::atomic<u64> written{0}; // slots complete (the walker's count)
    alignas(64) std::atomic<u64> done{0};    // slots replayed (the helper's count)
    alignas(64) std::atomic<bool> asleep{false};
    alignas(64) u64 left = 0; // the walker's: slots complete (what it stores in `written`)
    u64 done_seen = 0;        // the helper's count when the walker last read it
    u8* at = nullptr;         // the slot being written: where the next note goes,
    u8* end = nullptr;        // and where its room ends (nullptr: no slot open)
    alignas(64) u64 local[kRecordSlotBytes / 8] = {}; // the slot when the walker replays its own notes
};

Recorder& GetRecorder() {
    static Recorder recorder;
    return recorder;
}

bool RecordOnHelper() {
    static const bool on = Config::Get().gpu_record_thread;
    return on;
}

template <typename T>
T TakeNote(const u8*& at) {
    T value;
    std::memcpy(&value, at, sizeof(T));
    at += (sizeof(T) + 3) & ~size_t{3};
    return value;
}

// Replays one slot's notes into the command buffer it names.
void ReplaySlot(const u8* at) {
    const VkCommandBuffer c = TakeNote<VkCommandBuffer>(at);
    for (;;) {
        const u32 op = TakeNote<u32>(at);
        switch (op) {
        case kRecEnd: return;
        case kRecDepthTest: Vk::vkCmdSetDepthTestEnable(c, TakeNote<u32>(at)); break;
        case kRecDepthWrite: Vk::vkCmdSetDepthWriteEnable(c, TakeNote<u32>(at)); break;
        case kRecDepthCompare: Vk::vkCmdSetDepthCompareOp(c, TakeNote<VkCompareOp>(at)); break;
        case kRecStencilTest: Vk::vkCmdSetStencilTestEnable(c, TakeNote<u32>(at)); break;
        case kRecStencilOp: {
            const RecStencilOp v = TakeNote<RecStencilOp>(at);
            Vk::vkCmdSetStencilOp(c, v.face, v.fail, v.pass, v.depth_fail, v.compare);
            break;
        }
        case kRecStencilCompareMask: {
            const RecStencilValue v = TakeNote<RecStencilValue>(at);
            Vk::vkCmdSetStencilCompareMask(c, v.face, v.value);
            break;
        }
        case kRecStencilWriteMask: {
            const RecStencilValue v = TakeNote<RecStencilValue>(at);
            Vk::vkCmdSetStencilWriteMask(c, v.face, v.value);
            break;
        }
        case kRecStencilReference: {
            const RecStencilValue v = TakeNote<RecStencilValue>(at);
            Vk::vkCmdSetStencilReference(c, v.face, v.value);
            break;
        }
        case kRecCull: Vk::vkCmdSetCullMode(c, TakeNote<u32>(at)); break;
        case kRecFrontFace: Vk::vkCmdSetFrontFace(c, TakeNote<VkFrontFace>(at)); break;
        case kRecDepthBiasOn: Vk::vkCmdSetDepthBiasEnable(c, TakeNote<u32>(at)); break;
        case kRecDepthBias: {
            const std::array<float, 3> v = TakeNote<std::array<float, 3>>(at);
            Vk::vkCmdSetDepthBias(c, v[0], v[1], v[2]);
            break;
        }
        case kRecBlendConstants: {
            const std::array<float, 4> v = TakeNote<std::array<float, 4>>(at);
            Vk::vkCmdSetBlendConstants(c, v.data());
            break;
        }
        case kRecFeedback: Vk::vkCmdSetAttachmentFeedbackLoopEnableEXT(c, TakeNote<VkImageAspectFlags>(at)); break;
        case kRecDepthBoundsOn: Vk::vkCmdSetDepthBoundsTestEnable(c, TakeNote<u32>(at)); break;
        case kRecDepthBounds: {
            const std::array<float, 2> v = TakeNote<std::array<float, 2>>(at);
            Vk::vkCmdSetDepthBounds(c, v[0], v[1]);
            break;
        }
        case kRecViewport: {
            const VkViewport v = TakeNote<VkViewport>(at);
            Vk::vkCmdSetViewport(c, 0, 1, &v);
            break;
        }
        case kRecScissor: {
            const VkRect2D v = TakeNote<VkRect2D>(at);
            Vk::vkCmdSetScissor(c, 0, 1, &v);
            break;
        }
        case kRecPush: {
            const RecPush v = TakeNote<RecPush>(at);
            Vk::vkCmdPushConstants(c, v.layout, kAllStages, 0, v.bytes, at);
            at += (v.bytes + 3) & ~3u;
            break;
        }
        case kRecPipeline: Vk::vkCmdBindPipeline(c, VK_PIPELINE_BIND_POINT_GRAPHICS, TakeNote<VkPipeline>(at)); break;
        case kRecIndex: {
            const RecIndex v = TakeNote<RecIndex>(at);
            Vk::vkCmdBindIndexBuffer(c, v.buffer, v.offset, v.type);
            break;
        }
        case kRecDrawIndexed: {
            const RecDrawIndexed v = TakeNote<RecDrawIndexed>(at);
            Vk::vkCmdDrawIndexed(c, v.count, v.instances, v.first, v.vertex_offset, 0);
            break;
        }
        case kRecDraw: {
            const RecDraw v = TakeNote<RecDraw>(at);
            Vk::vkCmdDraw(c, v.count, v.instances, v.first, 0);
            break;
        }
        case kRecDrawIndexedIndirect: {
            const RecIndirect v = TakeNote<RecIndirect>(at);
            Vk::vkCmdDrawIndexedIndirect(c, v.buffer, v.offset, v.count, v.stride);
            break;
        }
        case kRecDrawIndirect: {
            const RecIndirect v = TakeNote<RecIndirect>(at);
            Vk::vkCmdDrawIndirect(c, v.buffer, v.offset, v.count, v.stride);
            break;
        }
        case kRecBeginQuery: {
            const RecQuery v = TakeNote<RecQuery>(at);
            Vk::vkCmdBeginQuery(c, v.pool, v.slot, v.flags);
            break;
        }
        case kRecEndQuery: {
            const RecQuery v = TakeNote<RecQuery>(at);
            Vk::vkCmdEndQuery(c, v.pool, v.slot);
            break;
        }
        default: return; // not written by NoteCommand: nothing after it is trusted
        }
    }
}

void RecorderThread() {
    SetThreadDescription(GetCurrentThread(), L"draw recorder");
    Recorder& r = GetRecorder();
    for (;;) {
        const u64 from = r.done.load(std::memory_order_relaxed);
        u64 until = r.written.load(std::memory_order_acquire);
        for (u32 spin = 0; until == from && spin < 4000; ++spin) { // draws come every microsecond or so
            _mm_pause();
            until = r.written.load(std::memory_order_acquire);
        }
        if (until == from) { // nothing for a while (between frames): sleep until a slot comes
            r.asleep.store(true);
            if (r.written.load() == from) {
                r.written.wait(from);
            }
            r.asleep.store(false, std::memory_order_relaxed);
            continue;
        }
        for (u64 n = from; n < until; ++n) {
            ReplaySlot(reinterpret_cast<const u8*>(r.ring[n % kRecordSlots].words));
            r.done.store(n + 1, std::memory_order_release); // its slot may be written again
        }
    }
}

// Closes the slot being written: replayed at once (gpu_record_thread=0) or left to the helper.
void CloseRecordSlot() {
    Recorder& r = GetRecorder();
    if (r.at == nullptr) {
        return;
    }
    const u32 end = kRecEnd;
    std::memcpy(r.at, &end, 4); // there is always room for it (NoteCommand keeps 4 bytes)
    r.at = r.end = nullptr;
    if (!RecordOnHelper()) {
        ReplaySlot(reinterpret_cast<const u8*>(r.local));
        return;
    }
    r.written.store(++r.left, std::memory_order_release);
    if (r.asleep.load(std::memory_order_relaxed)) {
        r.written.notify_one();
    }
}

// Room for a note of `bytes` in the slot being written, a new slot (for `commands`) when none is
// open or it is full.
u8* RecordRoom(VkCommandBuffer commands, u32 bytes) {
    Recorder& r = GetRecorder();
    if (r.at != nullptr && static_cast<size_t>(r.end - r.at) >= bytes + 4ull) {
        u8* at = r.at;
        r.at += bytes;
        return at;
    }
    CloseRecordSlot();
    u64* slot = r.local;
    if (RecordOnHelper()) {
        if (!r.started) {
            r.started = true;
            std::thread(RecorderThread).detach();
        }
        const u64 n = r.left;
        while (n - r.done_seen >= kRecordSlots) { // all slots seem to wait to be replayed: look again
            r.done_seen = r.done.load(std::memory_order_acquire);
            if (n - r.done_seen < kRecordSlots) {
                break;
            }
            if (r.asleep.load()) {
                r.written.notify_one();
            }
            _mm_pause();
        }
        slot = r.ring[n % kRecordSlots].words;
    }
    r.at = reinterpret_cast<u8*>(slot);
    r.end = r.at + kRecordSlotBytes;
    std::memcpy(r.at, &commands, sizeof(commands));
    r.at += 8;
    u8* at = r.at;
    r.at += bytes;
    return at;
}

// A note for `commands`: the operation and its values.
template <typename T>
void NoteCommand(VkCommandBuffer commands, RecordOp op, const T& value) {
    const u32 size = (sizeof(T) + 3) & ~3u;
    u8* at = RecordRoom(commands, 4 + size);
    std::memcpy(at, &op, 4);
    std::memcpy(at + 4, &value, sizeof(T));
}

void NotePush(VkCommandBuffer commands, VkPipelineLayout layout, const void* data, u32 bytes) {
    const u32 size = (sizeof(RecPush) + 3) & ~3u;
    u8* at = RecordRoom(commands, 4 + size + ((bytes + 3) & ~3u));
    const u32 op = kRecPush;
    const RecPush head{layout, bytes};
    std::memcpy(at, &op, 4);
    std::memcpy(at + 4, &head, sizeof(head));
    std::memcpy(at + 4 + size, data, bytes);
}

// Waits until every note left has been replayed (closing the slot being written first).
void DrainRecorder() {
    CloseRecordSlot();
    if (!RecordOnHelper()) {
        return;
    }
    Recorder& r = GetRecorder();
    const u64 until = r.written.load(std::memory_order_relaxed);
    while (r.done.load(std::memory_order_acquire) != until) {
        if (r.asleep.load()) {
            r.written.notify_one();
        }
        _mm_pause();
    }
}

// The batch's command buffer, for recording into it directly: the notes left go first.
VkCommandBuffer Direct(State& s) {
    DrainRecorder();
    return s.commands;
}

void ImageBarrier(VkCommandBuffer commands, VkImage image, VkImageAspectFlags aspect,
                  VkImageLayout from, VkImageLayout to) {
    VkImageMemoryBarrier barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    barrier.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_TRANSFER_READ_BIT |
                            VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT |
                            VK_ACCESS_SHADER_WRITE_BIT;
    barrier.dstAccessMask = barrier.srcAccessMask | VK_ACCESS_COLOR_ATTACHMENT_READ_BIT |
                            VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_SHADER_READ_BIT;
    barrier.oldLayout = from;
    barrier.newLayout = to;
    barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.image = image;
    barrier.subresourceRange =
        VkImageSubresourceRange{aspect, 0, VK_REMAINING_MIP_LEVELS, 0, VK_REMAINING_ARRAY_LAYERS};
    Vk::vkCmdPipelineBarrier(commands, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                             VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0, nullptr, 1, &barrier);
}

u32 g_frame_layout_changes = 0, g_frame_read_copies = 0; // gpu_times: per frame, for the log

void MoveTo(VkCommandBuffer commands, Target& target, VkImageLayout layout, bool keep_contents = true) {
    if (target.layout != layout) {
        ++g_frame_layout_changes;
        ImageBarrier(commands, target.image, AspectOf(target),
                     keep_contents ? target.layout : VK_IMAGE_LAYOUT_UNDEFINED, layout);
        target.layout = layout;
    }
}

// The layout a picture is in while it is read as a texture.
VkImageLayout ReadLayout(const Target& target) {
    return target.depth     ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL
           : target.general ? VK_IMAGE_LAYOUT_GENERAL
                            : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
}

// Zeroes a picture nothing has been drawn into yet. Not inside a rendering scope.
void ClearFresh(VkCommandBuffer commands, Target& target) {
    if (!target.fresh) {
        return;
    }
    target.fresh = false;
    MoveTo(commands, target, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, false);
    const VkImageSubresourceRange whole{AspectOf(target), 0, VK_REMAINING_MIP_LEVELS, 0,
                                        VK_REMAINING_ARRAY_LAYERS};
    if (target.depth) {
        const VkClearDepthStencilValue zero{0.0f, 0};
        Vk::vkCmdClearDepthStencilImage(commands, target.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &zero,
                                        1, &whole);
    } else {
        const VkClearColorValue zero{};
        Vk::vkCmdClearColorImage(commands, target.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &zero, 1,
                                 &whole);
    }
}

// gpu_submit_thread: the batches that go ahead are handed to the driver (vkQueueSubmit) by a thread
// of their own, the "batch sender", in the order they were posted; the walker goes on recording.
// The walker still takes the bytes of the game's pages into the staging buffer itself (SyncMemory),
// before the game may see that the card got this far. Every other use of the queue (a batch that
// is waited for, the textures' submissions, the window's picture) first waits until the sender has
// handed over everything posted (DrainSender): the queue keeps the walker's order and is used by
// one thread at a time. Fences are reset and timeline values counted by the walker before posting.
// A fence is waited for only after a drain (FinishAll, ReleasePrevious): while vkQueueSubmit has it,
// no other thread may use it (review of 21/11/2026). A submission that fails leaves its fence and
// its timeline value never signaled: those waits are then skipped (SenderFailed), and WaitMark
// waits in steps that look at it, so nothing hangs and the GPU view stops (s.broken).
struct SendNote {
    VkCommandBuffer commands[2] = {};
    u32 command_count = 0;
    VkSemaphore signals[2] = {};
    u64 signal_values[2] = {};
    u32 signal_count = 0;
    bool timeline = false;            // signal_values go with a timeline semaphore
    VkSemaphore wait = VK_NULL_HANDLE; // the window's picture (PresentAhead), at every stage
    VkFence fence = VK_NULL_HANDLE;
    const std::vector<State::CardTrace>* card_textures = nullptr;
};
struct Sender {
    std::mutex lock;
    std::condition_variable wake, drained;
    std::deque<SendNote> notes;
    u64 posted = 0, sent = 0;
    bool started = false;
    std::atomic<bool> failed{false};
    std::atomic<u64> send_ticks{0}; // QueryPerformanceCounter ticks in vkQueueSubmit, for the pace line
};
Sender& GetSender() {
    static Sender sender;
    return sender;
}
bool SendOnHelper() {
    static const bool on = Config::Get().gpu_submit_thread;
    return on;
}

double MillisecondsSince(const LARGE_INTEGER& start);

void TraceCardSubmit(const std::vector<State::CardTrace>* textures, u64 us) {
    if (textures) {
        for (const auto& item : *textures) {
            const auto& trace = *item.texture;
            Textures::TraceEvent(trace, "upload_submit", us, trace.frame, trace.descriptor);
        }
    }
}

void CompleteCardTextures(State& s, State::Batch& batch, bool done) {
    if (batch.card_textures.empty() && batch.card_pending == 0) {
        return;
    }
    if (done && !batch.card_textures.empty()) {
        const u64 us = Log::Microseconds();
        const u32 query_count = static_cast<u32>(std::min<size_t>(batch.card_textures.size() * 2, kTextureQueries));
        std::vector<u64> ticks(batch.texture_pool != VK_NULL_HANDLE ? query_count : 0);
        const bool times = !ticks.empty() &&
            Vk::vkGetQueryPoolResults(s.g->device, batch.texture_pool, 0, query_count, ticks.size() * sizeof(u64),
                                      ticks.data(), sizeof(u64), VK_QUERY_RESULT_64_BIT) == VK_SUCCESS;
        for (const auto& item : batch.card_textures) {
            const auto& trace = *item.texture;
            if (times && item.query < query_count) {
                // The detail is the device timestamp. The host timestamp is when we read it.
                Textures::TraceEvent(trace, "convert_start", us, trace.frame, trace.descriptor, ticks[item.query]);
                Textures::TraceEvent(trace, "convert_end", us, trace.frame, trace.descriptor, ticks[item.query + 1]);
            }
            Textures::TraceEvent(trace, "gpu_ready", us, s.frame, trace.descriptor);
        }
    }
    batch.card_textures.clear();
    batch.card_pending = 0;
}

void SenderThread(VkQueue queue) {
    SetThreadDescription(GetCurrentThread(), L"batch sender");
    Sender& d = GetSender();
    for (;;) {
        SendNote note;
        {
            std::unique_lock guard(d.lock);
            d.wake.wait(guard, [&d] { return !d.notes.empty(); });
            note = d.notes.front();
        }
        const VkPipelineStageFlags window_stage = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
        VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        submit.commandBufferCount = note.command_count;
        submit.pCommandBuffers = note.commands;
        VkTimelineSemaphoreSubmitInfo raise{VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO};
        if (note.timeline) {
            raise.signalSemaphoreValueCount = note.signal_count;
            raise.pSignalSemaphoreValues = note.signal_values;
            submit.pNext = &raise;
        }
        submit.signalSemaphoreCount = note.signal_count;
        submit.pSignalSemaphores = note.signals;
        if (note.wait != VK_NULL_HANDLE) {
            submit.waitSemaphoreCount = 1;
            submit.pWaitSemaphores = &note.wait;
            submit.pWaitDstStageMask = &window_stage;
        }
        LARGE_INTEGER start, end;
        const u64 submitted_at = note.card_textures ? Log::Microseconds() : 0;
        QueryPerformanceCounter(&start);
        const VkResult result = Vk::vkQueueSubmit(queue, 1, &submit, note.fence);
        QueryPerformanceCounter(&end);
        d.send_ticks.fetch_add(static_cast<u64>(end.QuadPart - start.QuadPart), std::memory_order_relaxed);
        if (result != VK_SUCCESS) {
            LOG_ERROR(kLog, "vkQueueSubmit (batch sender): %s", Vk::ResultName(result));
            d.failed.store(true);
        } else {
            TraceCardSubmit(note.card_textures, submitted_at);
        }
        {
            std::lock_guard guard(d.lock);
            d.notes.pop_front();
            ++d.sent;
        }
        d.drained.notify_all();
    }
}

void PostSend(State& s, const SendNote& note) {
    Sender& d = GetSender();
    {
        std::lock_guard guard(d.lock);
        if (!d.started) {
            d.started = true;
            std::thread(SenderThread, s.g->queue).detach();
        }
        d.notes.push_back(note);
        ++d.posted;
    }
    d.wake.notify_one();
}

// Before any other use of the queue: everything posted has been handed to the driver.
void DrainSender(State& s) {
    if (!SendOnHelper()) {
        return;
    }
    Sender& d = GetSender();
    {
        std::unique_lock guard(d.lock);
        d.drained.wait(guard, [&d] { return d.sent == d.posted; });
    }
    if (d.failed.load() && !s.broken) {
        s.broken = true; // as Check does for a submission that failed on this thread
    }
}

// A submission of the batch sender failed: its fence and timeline value are never signaled.
bool SenderFailed() {
    return SendOnHelper() && GetSender().failed.load(std::memory_order_relaxed);
}

// Sends a batch of commands to the card and waits for it; `first`, when given, is a batch that
// runs before it (the copies that bring the card's copy of the game's memory up to date).
bool SubmitAndWait(State& s, VkCommandBuffer commands, const Host::Presenter::Target* target,
                   VkCommandBuffer first = VK_NULL_HANDLE, const std::vector<State::CardTrace>* textures = nullptr) {
    DrainSender(s); // gpu_submit_thread: the batches posted before this one go first
    const Graphics& g = *s.g;
    const VkPipelineStageFlags wait_stage = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
    const VkCommandBuffer both[2] = {first, commands};
    VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    submit.commandBufferCount = first != VK_NULL_HANDLE ? 2 : 1;
    submit.pCommandBuffers = first != VK_NULL_HANDLE ? both : &commands;
    if (target != nullptr) {
        submit.waitSemaphoreCount = 1;
        submit.pWaitSemaphores = &target->acquired;
        submit.pWaitDstStageMask = &wait_stage;
        submit.signalSemaphoreCount = 1;
        submit.pSignalSemaphores = &target->rendered;
    }
    Vk::vkResetFences(g.device, 1, &s.fence);
    LARGE_INTEGER start, end, frequency;
    const u64 submitted_at = textures ? Log::Microseconds() : 0;
    QueryPerformanceCounter(&start);
    const bool submitted = Check(s, Vk::vkQueueSubmit(g.queue, 1, &submit, s.fence), "vkQueueSubmit");
    if (submitted) {
        TraceCardSubmit(textures, submitted_at);
    }
    const bool done = submitted &&
                      Check(s, Vk::vkWaitForFences(g.device, 1, &s.fence, VK_TRUE, UINT64_MAX), "vkWaitForFences");
    QueryPerformanceCounter(&end);
    QueryPerformanceFrequency(&frequency);
    s.frame_submits += 1;
    AddWait(s, static_cast<double>(end.QuadPart - start.QuadPart) * 1000.0 / static_cast<double>(frequency.QuadPart));
    return done;
}

void QueueTranslation(State& s, std::function<void()> translate);

bool CardTextureFits(const State& s, const Textures::Setup::CardJob& job);
void RecordCardTexture(State& s, const Textures::Setup::CardJob& job);

bool Init(State& s) {
    s.g = Host::Presenter::GetGraphics();
    if (s.g == nullptr) {
        return false;
    }
    const Graphics& g = *s.g;
    if (g.host_pointer_alignment == 0 || Vk::vkGetMemoryHostPointerPropertiesEXT == nullptr) {
        LOG_ERROR(kLog, "the graphics card cannot be given the game's memory "
                        "(VK_EXT_external_memory_host is missing): no GPU view");
        return false;
    }
    if (g.push_constant_bytes < sizeof(Gcn::ShaderConstants)) {
        LOG_ERROR(kLog, "the graphics card takes %u bytes of per-draw constants and %zu are needed: "
                        "no GPU view",
                  g.push_constant_bytes, sizeof(Gcn::ShaderConstants));
        return false;
    }
    s.upscaler = Host::Upscaler::Initial();
    Host::Presenter::TakeOver();
    Host::Presenter::SetStatus(L"game scene drawn by the graphics card");

    VkCommandPoolCreateInfo pool{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    pool.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    pool.queueFamilyIndex = g.queue_family;
    VkCommandBuffer buffers[2 + kBatches] = {};
    VkCommandBufferAllocateInfo allocate{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    allocate.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    allocate.commandBufferCount = static_cast<u32>(std::size(buffers));
    VkFenceCreateInfo fence{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    if (!Check(s, Vk::vkCreateCommandPool(g.device, &pool, nullptr, &s.pool), "vkCreateCommandPool")) {
        return false;
    }
    allocate.commandPool = s.pool;
    if (!Check(s, Vk::vkAllocateCommandBuffers(g.device, &allocate, buffers), "vkAllocateCommandBuffers") ||
        !Check(s, Vk::vkCreateFence(g.device, &fence, nullptr, &s.fence), "vkCreateFence")) {
        return false;
    }
    s.side = buffers[0];
    s.sync = buffers[1];
    // The batches' own command buffers come from a pool of their own: a helper records the draws
    // into them (gpu_record_thread) while this thread records into the others (texture copies, the
    // memory's copies), and Vulkan wants one thread at a time on a pool.
    VkCommandBuffer batch_buffers[kBatches] = {};
    if (!Check(s, Vk::vkCreateCommandPool(g.device, &pool, nullptr, &s.batch_pool), "vkCreateCommandPool")) {
        return false;
    }
    allocate.commandPool = s.batch_pool;
    allocate.commandBufferCount = kBatches;
    if (!Check(s, Vk::vkAllocateCommandBuffers(g.device, &allocate, batch_buffers), "vkAllocateCommandBuffers")) {
        return false;
    }
    for (u32 n = 0; n < kBatches; ++n) {
        s.batches[n].commands = batch_buffers[n];
        s.batches[n].sync = buffers[2 + n];
        if (!Check(s, Vk::vkCreateFence(g.device, &fence, nullptr, &s.batches[n].fence), "vkCreateFence")) {
            return false;
        }
    }
    if (g.timeline) {
        VkSemaphoreTypeCreateInfo type{VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO};
        type.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
        VkSemaphoreCreateInfo semaphore{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
        semaphore.pNext = &type;
        if (Vk::vkCreateSemaphore(g.device, &semaphore, nullptr, &s.timeline) != VK_SUCCESS) {
            s.timeline = VK_NULL_HANDLE;
        }
    }
    s.commands = s.batches[0].commands;
    void* stage = nullptr;
    if (CreateHostBuffer(s, kStageBytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, &s.stage, &stage)) {
        s.stage_data = static_cast<u8*>(stage);
    }

    // What translated programs expect around them (gcn_spirv.h): the game's memory in set 0, the
    // textures and samplers in set 1, and the per-draw constants.
    const VkShaderStageFlags stages = kAllStages;
    const VkShaderStageFlags texture_stages = kAllStages; // vertex programs read textures too (VertexFor)
    // The game's memory as programs read it; the global store; the game's own pages, for
    // writes; the flags of the pieces of the memory programs wrote.
    // (Binding 5: the scratch buffer of indirect draws of quads, BuildQuadProgram; binding 6: the
    // de-tiling buffer of BuildDetileProgram.)
    VkDescriptorSetLayoutBinding memory_bindings[7] = {};
    for (u32 n = 0; n < 7; ++n) {
        memory_bindings[n].binding = n;
        memory_bindings[n].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        memory_bindings[n].descriptorCount = 1;
        memory_bindings[n].stageFlags = stages;
    }
    VkDescriptorSetLayoutBinding texture_bindings[4] = {};
    texture_bindings[3].binding = 3;
    texture_bindings[3].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
    texture_bindings[3].descriptorCount = Gcn::kVolumeTextureSlots;
    texture_bindings[3].stageFlags = texture_stages;
    texture_bindings[2].binding = 2;
    texture_bindings[2].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
    texture_bindings[2].descriptorCount = Gcn::kIntegerTextureSlots;
    texture_bindings[2].stageFlags = texture_stages;
    texture_bindings[0].binding = 0;
    texture_bindings[0].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
    texture_bindings[0].descriptorCount = Gcn::kTextureSlots;
    texture_bindings[0].stageFlags = texture_stages;
    texture_bindings[1].binding = 1;
    texture_bindings[1].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLER;
    texture_bindings[1].descriptorCount = Gcn::kSamplerSlots;
    texture_bindings[1].stageFlags = texture_stages;
    VkDescriptorSetLayoutCreateInfo memory_layout{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    memory_layout.bindingCount = static_cast<u32>(std::size(memory_bindings));
    memory_layout.pBindings = memory_bindings;
    VkDescriptorSetLayoutCreateInfo texture_layout{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    texture_layout.bindingCount = 4;
    texture_layout.pBindings = texture_bindings;
    // The arrays as slots the card looks up when a program runs: without this the driver sets
    // up a table for the whole array whenever a program that names it is bound, several
    // microseconds a draw. Slots no pending command uses may then be changed at any time.
    const VkDescriptorBindingFlags slot_flags[4] = {
        VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT | VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT |
            VK_DESCRIPTOR_BINDING_UPDATE_UNUSED_WHILE_PENDING_BIT,
        VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT | VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT |
            VK_DESCRIPTOR_BINDING_UPDATE_UNUSED_WHILE_PENDING_BIT,
        VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT | VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT |
            VK_DESCRIPTOR_BINDING_UPDATE_UNUSED_WHILE_PENDING_BIT,
        VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT | VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT |
            VK_DESCRIPTOR_BINDING_UPDATE_UNUSED_WHILE_PENDING_BIT};
    VkDescriptorSetLayoutBindingFlagsCreateInfo slot_info{
        VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO};
    slot_info.bindingCount = 4;
    slot_info.pBindingFlags = slot_flags;
    if (g.slot_arrays) {
        texture_layout.pNext = &slot_info;
        texture_layout.flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_UPDATE_AFTER_BIND_POOL_BIT;
    }
    const VkDescriptorPoolSize pool_sizes[] = {{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 7},
                                               {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,
                                                Gcn::kTextureSlots + Gcn::kIntegerTextureSlots +
                                                    Gcn::kVolumeTextureSlots},
                                               {VK_DESCRIPTOR_TYPE_SAMPLER, Gcn::kSamplerSlots}};
    VkDescriptorPoolCreateInfo descriptor_pool{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    descriptor_pool.flags = g.slot_arrays ? VK_DESCRIPTOR_POOL_CREATE_UPDATE_AFTER_BIND_BIT : 0;
    descriptor_pool.maxSets = 2;
    descriptor_pool.poolSizeCount = static_cast<u32>(std::size(pool_sizes));
    descriptor_pool.pPoolSizes = pool_sizes;
    VkDescriptorSetLayoutBinding written_binding{};
    written_binding.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
    written_binding.descriptorCount = Gcn::kStorageSlots;
    written_binding.stageFlags = texture_stages;
    VkDescriptorSetLayoutCreateInfo written_layout{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    written_layout.bindingCount = 1;
    written_layout.pBindings = &written_binding;
    const VkDescriptorPoolSize written_size{VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 512 * Gcn::kStorageSlots};
    VkDescriptorPoolCreateInfo written_pool{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    written_pool.maxSets = 512;
    written_pool.poolSizeCount = 1;
    written_pool.pPoolSizes = &written_size;
    VkDescriptorPool descriptors = VK_NULL_HANDLE;
    VkDescriptorSetLayout layouts[3] = {};
    if (!Check(s, Vk::vkCreateDescriptorSetLayout(g.device, &written_layout, nullptr, &layouts[2]),
               "vkCreateDescriptorSetLayout") ||
        !Check(s, Vk::vkCreateDescriptorPool(g.device, &written_pool, nullptr, &s.written_pool),
               "vkCreateDescriptorPool")) {
        return false;
    }
    s.written_layout = layouts[2];
    if (!Check(s, Vk::vkCreateDescriptorSetLayout(g.device, &memory_layout, nullptr, &layouts[0]),
               "vkCreateDescriptorSetLayout") ||
        !Check(s, Vk::vkCreateDescriptorSetLayout(g.device, &texture_layout, nullptr, &layouts[1]),
               "vkCreateDescriptorSetLayout") ||
        !Check(s, Vk::vkCreateDescriptorPool(g.device, &descriptor_pool, nullptr, &descriptors),
               "vkCreateDescriptorPool")) {
        return false;
    }
    VkDescriptorSet sets[2] = {};
    VkDescriptorSetAllocateInfo set{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    set.descriptorPool = descriptors;
    set.descriptorSetCount = 2;
    set.pSetLayouts = layouts;
    VkPushConstantRange range{stages, 0, sizeof(Gcn::ShaderConstants)};
    VkPipelineLayoutCreateInfo layout{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    layout.setLayoutCount = 3;
    layout.pSetLayouts = layouts;
    layout.pushConstantRangeCount = 1;
    layout.pPushConstantRanges = &range;
    if (!Check(s, Vk::vkAllocateDescriptorSets(g.device, &set, sets), "vkAllocateDescriptorSets") ||
        !Check(s, Vk::vkCreatePipelineLayout(g.device, &layout, nullptr, &s.layout),
               "vkCreatePipelineLayout")) {
        return false;
    }
    s.memory_set = sets[0];
    s.texture_set = sets[1];
    // The GPU's global store: a small memory of the card's own that every program sees and the
    // command stream fills and copies from (the counters of the buffers programs append to).
    void* store = nullptr;
    VkBuffer store_buffer = VK_NULL_HANDLE;
    if (!CreateHostBuffer(s, 4ull * Gcn::kGlobalStoreWords,
                          VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT |
                              VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                          &store_buffer, &store)) {
        return false;
    }
    s.store_buffer = store_buffer;
    s.global_store = static_cast<u8*>(store);
    std::memset(s.global_store, 0, 4ull * Gcn::kGlobalStoreWords);
    const VkDescriptorBufferInfo store_range{store_buffer, 0, VK_WHOLE_SIZE};
    VkWriteDescriptorSet store_write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    store_write.dstSet = s.memory_set;
    store_write.dstBinding = 1;
    store_write.descriptorCount = 1;
    store_write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    store_write.pBufferInfo = &store_range;
    Vk::vkUpdateDescriptorSets(g.device, 1, &store_write, 0, nullptr);

    s.stand_in = CreateModule(s, BuildStandInProgram());
    if (s.stand_in == VK_NULL_HANDLE) {
        s.broken = true;
        return false;
    }
    const auto own_picture = [&](Target* target) {
        target->width = kWidth;
        target->height = kHeight;
        target->format = VK_FORMAT_R8G8B8A8_UNORM;
        return CreateTargetImage(s, target);
    };
    s.written_stand_in.width = s.written_stand_in.height = 1;
    s.written_stand_in.format = VK_FORMAT_R8G8B8A8_UNORM;
    if (!own_picture(&s.blank) || !own_picture(&s.capture_picture) ||
        !CreateTargetImage(s, &s.written_stand_in)) {
        return false;
    }
    Textures::Setup setup;
    setup.graphics = s.g;
    setup.pool = s.pool;
    setup.descriptor_set = s.texture_set;
    if (Config::Get().gpu_textures_ahead) { // new textures' pixels put in order by the helpers
        setup.later = [&s](std::function<void()> job) { QueueTranslation(s, std::move(job)); };
    }
    setup.before_queue = [&s] { DrainSender(s); }; // gpu_submit_thread: the posted batches go first
    if (Config::Get().gpu_quiet_textures) {
        // chunk_written: per part of the memory, the frame of the last write known there (StampWritten).
        setup.quiet = [&s](u64 address, u64 bytes, u64 frames) {
            if (s.chunk_written.empty() || address < s.memory_base || bytes == 0 || frames > s.frame ||
                address + bytes > s.memory_base + s.memory_size) {
                return false;
            }
            const u64 since = s.frame - frames; // the frame the texture was last looked at
            const u64 last = (address + bytes - 1 - s.memory_base) / kSyncChunk;
            for (u64 n = (address - s.memory_base) / kSyncChunk; n <= last; ++n) {
                if (s.chunk_written[n] >= since) {
                    return false;
                }
            }
            return true;
        };
    }
    if (Config::Get().gpu_card_textures) {
        // New textures put in row order on the card, in the batch being recorded (RecordCardTexture),
        // once the de-tiling program is made (below; no texture is asked for before the start is over).
        setup.card_fits = [&s](const Textures::Setup::CardJob& job) { return CardTextureFits(s, job); };
        setup.card_upload = [&s](const Textures::Setup::CardJob& job) { RecordCardTexture(s, job); };
    }
    if (!s.textures.Start(setup)) {
        s.broken = true;
        return false;
    }
    if (Config::Get().translator_check) {
        if (!g.transform_feedback || Vk::vkCmdBeginTransformFeedbackEXT == nullptr) {
            LOG_WARN(kLog, "translator_check needs vertex capture, which this card lacks");
        } else {
            void* data = nullptr;
            if (!CreateHostBuffer(s, 16ull * kCheckVertices,
                                  VK_BUFFER_USAGE_TRANSFORM_FEEDBACK_BUFFER_BIT_EXT, &s.capture, &data, true)) {
                return false;
            }
            s.capture_data = static_cast<const float*>(data);
            if (!CreateHostBuffer(s, kCheckInputBytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                                  &s.vertex_check_buffer, &data, true)) {
                return false;
            }
            s.vertex_check_data = static_cast<const u32*>(data);
        }
    }
    if (Config::Get().compute_check) {
        if (!Config::Get().gpu_compute) {
            LOG_WARN(kLog, "compute_check needs the game's compute programs on the card (gpu_compute)");
        } else {
            void* data = nullptr;
            if (!CreateHostBuffer(s, kComputeCheckBytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT, &s.check_buffer, &data,
                                  true)) {
                return false;
            }
            s.check_data = static_cast<u8*>(data);
            LOG_INFO(kLog, "compute check on: compute programs are compared with the interpreter at their first "
                           "dispatches (at most %u threads each, %llu MiB for the copies)",
                     Config::Get().compute_check_threads, static_cast<unsigned long long>(kComputeCheckBytes >> 20));
        }
    }
    LOG_INFO(kLog, "GPU view on: the game's frame is drawn by the graphics card");
    return true;
}

void StartPrepare(State& s);

constexpr u64 kSparseBlock = 64ull << 10; // the card's own page: 2 MiB kept 3.27 of 3.6 GiB (city, 05/12)
constexpr u64 kSparsePool = 64ull << 20;

// gpu_mirror_sparse: every block under these bytes (offsets in the copy, end not included) has memory.
bool AllResident(const State& s, u64 start, u64 end) {
    end = std::min(end, s.memory_size);
    for (u64 b = start / s.sparse_block; start < end && b <= (end - 1) / s.sparse_block; ++b) {
        if (s.resident[b] != 1) {
            return false;
        }
    }
    return true;
}

// gpu_mirror_sparse: the game's bytes of one block of the copy are all zero.
bool GameBlockZero(const State& s, u64 block) {
    const u64 at = block * s.sparse_block;
    const u64* words = reinterpret_cast<const u64*>(s.memory_base + at);
    const u64 count = std::min(s.sparse_block, s.memory_size - at) / 8;
    for (u64 i = 0; i < count; ++i) {
        if (words[i] != 0) {
            return false;
        }
    }
    return true;
}

// gpu_mirror_sparse: gives card memory to these blocks of `buffer` (cut from 64 MiB pieces, never
// given back) and waits until the card has done it. The queue must have nothing on it that reads them.
bool BindBlocks(State& s, VkBuffer buffer, const std::vector<u32>& blocks) {
    if (blocks.empty()) {
        return true;
    }
    const Graphics& g = *s.g;
    std::vector<VkSparseMemoryBind> binds;
    binds.reserve(blocks.size());
    for (const u32 block : blocks) {
        static const u64 full_test_at = static_cast<u64>(Config::Get().gpu_mirror_sparse_full_at) * 1'000'000ull;
        const u64 test_now = Log::Microseconds();
        const bool test_full = full_test_at != 0 && test_now >= full_test_at && test_now < full_test_at + 10'000'000ull;
        static bool test_full_began = false;
        if (test_full && !test_full_began) {
            test_full_began = true;
            s.sparse_pool_used = kSparsePool; // the card is full just as the piece in use runs out
        }
        if (s.sparse_pools.empty() || s.sparse_pool_used + s.sparse_block > kSparsePool) {
            VkMemoryAllocateInfo allocate{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
            allocate.allocationSize = kSparsePool;
            allocate.memoryTypeIndex = s.sparse_type;
            // A new piece of card memory takes 5 to 20 ms on Windows (the other ports' notes, research of
            // 05/12/2026): the next one is asked for ahead, on another thread, and taken here.
            VkDeviceMemory pool = VK_NULL_HANDLE;
            VkResult result = VK_SUCCESS;
            // gpu_mirror_sparse_full_at: a full card for 10 s (the owed path, run on purpose).
            static const u64 full_at = static_cast<u64>(Config::Get().gpu_mirror_sparse_full_at) * 1'000'000ull;
            const u64 now_us = Log::Microseconds();
            const bool pretend_full = full_at != 0 && now_us >= full_at && now_us < full_at + 10'000'000ull;
            if (pretend_full) {
                result = VK_ERROR_OUT_OF_DEVICE_MEMORY;
            } else if (s.sparse_spare.valid()) {
                pool = s.sparse_spare.get();
            }
            if (pool == VK_NULL_HANDLE && !pretend_full) {
                result = Vk::vkAllocateMemory(g.device, &allocate, nullptr, &pool);
            }
            if (result == VK_SUCCESS) {
                const VkDevice device = g.device;
                try { // no exception may leave this thread (it runs the game's code): without a thread, the
                      // next piece is asked for here when it is needed
                    s.sparse_spare = std::async(std::launch::async, [device, allocate] {
                        VkDeviceMemory next = VK_NULL_HANDLE;
                        return Vk::vkAllocateMemory(device, &allocate, nullptr, &next) == VK_SUCCESS ? next
                                                                                                    : VK_NULL_HANDLE;
                    });
                } catch (...) {
                    s.sparse_spare = {};
                }
            }
            if (result != VK_SUCCESS && !s.sparse_reserve.empty()) {
                // The card has no room: a piece of the reserve taken at the start (the Julgador's
                // review of 05/12/2026: what programs write on a block without memory is lost for good,
                // so a full card must still find memory for the copy). Topped up when room comes back.
                pool = s.sparse_reserve.back();
                s.sparse_reserve.pop_back();
                ++s.sparse_reserve_used;
                result = VK_SUCCESS;
                LOG_WARN("health", "the card had no room for more of the copy of the game's memory: a reserve piece of "
                                   "%llu MiB used (%zu left)", kSparsePool >> 20, s.sparse_reserve.size());
            }
            if (result != VK_SUCCESS) {
                // Remembered: MakeResident does not try again for a few seconds (each try waits for the
                // card), and the log says it at most once a minute (review of 05/12/2026).
                s.sparse_failed_at = GetTickCount64();
                if (s.sparse_failed_said == 0 || s.sparse_failed_at - s.sparse_failed_said >= 60'000) {
                    s.sparse_failed_said = s.sparse_failed_at;
                    LOG_ERROR("health", "the card had no room for %llu MiB more of the copy of the game's memory (%s): "
                                        "what is written there is lost on the card",
                              kSparsePool >> 20, Vk::ResultName(result));
                }
                break;
            }
            s.sparse_pools.push_back(pool);
            s.sparse_pool_used = 0;
        }
        VkSparseMemoryBind bind{};
        bind.resourceOffset = static_cast<u64>(block) * s.sparse_block;
        bind.size = std::min(s.sparse_block, s.sparse_resource - bind.resourceOffset);
        bind.memory = s.sparse_pools.back();
        bind.memoryOffset = s.sparse_pool_used;
        s.sparse_pool_used += s.sparse_block;
        binds.push_back(bind);
    }
    if (binds.empty()) {
        return false;
    }
    VkSparseBufferMemoryBindInfo buffer_binds{buffer, static_cast<u32>(binds.size()), binds.data()};
    VkBindSparseInfo info{VK_STRUCTURE_TYPE_BIND_SPARSE_INFO};
    info.bufferBindCount = 1;
    info.pBufferBinds = &buffer_binds;
    Vk::vkResetFences(g.device, 1, &s.fence);
    if (!Check(s, Vk::vkQueueBindSparse(g.queue, 1, &info, s.fence), "vkQueueBindSparse") ||
        !Check(s, Vk::vkWaitForFences(g.device, 1, &s.fence, VK_TRUE, UINT64_MAX), "vkWaitForFences")) {
        return false;
    }
    for (size_t i = 0; i < binds.size(); ++i) {
        s.sparse_owed -= s.resident[blocks[i]] == 2 ? 1 : 0;
        s.resident[blocks[i]] = 1;
    }
    s.resident_blocks += binds.size();
    return binds.size() == blocks.size();
}

// gpu_mirror_sparse: the copy as a sparse buffer, with card memory only under the blocks that hold
// data now (a byte other than zero in the game's pages); the others read zero, as their bytes are,
// until something writes them (MakeResident). City, 05/12/2026: 1.84 GiB of the 3.6 GiB copy was
// never touched and all zero (census of gpu_look_audit); two independent reviews before the code
// (local\handoff\research\mirror-shrink-*.md).
bool StartSparse(State& s, VkBuffer copy, const VkMemoryRequirements& needs, u64 low, u64 size) {
    const Graphics& g = *s.g;
    s.sparse_type = MemoryType(g, needs.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    const u64 alignment = std::max<u64>(needs.alignment, 1);
    if (s.sparse_type == ~0u || kSparseBlock % alignment != 0) {
        LOG_WARN(kLog, "gpu_mirror_sparse: no memory type or a block of %llu KiB (the card wants %llu KiB): the "
                       "whole copy is kept", kSparseBlock >> 10, alignment >> 10);
        return false;
    }
    s.sparse_block = kSparseBlock;
    s.sparse_resource = needs.size;
    s.resident.assign((size + s.sparse_block - 1) / s.sparse_block, 0);
    std::vector<u32> with_data;
    for (size_t b = 0; b < s.resident.size(); ++b) {
        const u64* words = reinterpret_cast<const u64*>(low + b * s.sparse_block);
        const u64 count = std::min(s.sparse_block, size - b * s.sparse_block) / 8;
        for (u64 i = 0; i < count; ++i) {
            if (words[i] != 0) {
                with_data.push_back(static_cast<u32>(b));
                break;
            }
        }
    }
    DrainSender(s);
    Vk::vkQueueWaitIdle(g.queue);
    if (!BindBlocks(s, copy, with_data)) {
        return false;
    }
    for (u32 i = 0; i < Config::Get().gpu_mirror_sparse_reserve; ++i) {
        VkMemoryAllocateInfo allocate{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        allocate.allocationSize = kSparsePool;
        allocate.memoryTypeIndex = s.sparse_type;
        VkDeviceMemory piece = VK_NULL_HANDLE;
        if (Vk::vkAllocateMemory(g.device, &allocate, nullptr, &piece) == VK_SUCCESS) {
            s.sparse_reserve.push_back(piece);
        }
    }
    s.sparse = true;
    LOG_INFO(kLog, "gpu_mirror_sparse: the copy of the game's memory has card memory under %zu of its %zu blocks "
                   "of %llu KiB (%llu MiB): the rest is all zero and reads zero until written",
             with_data.size(), s.resident.size(), s.sparse_block >> 10,
             static_cast<unsigned long long>(with_data.size() * s.sparse_block) >> 20);
    return true;
}

// gpu_mirror_sparse: before anything writes these bytes of the copy on the card (the copies of the
// pages the game wrote, the card's own copies and fills, programs that write memory), the blocks
// under them get card memory, filled from the game's pages. Nothing on the queue may run meanwhile:
// the card is waited for (rare: when the game first uses memory it had left at zero).
// `zero_stays`: the bytes come from the game's pages (a look's copies): a block whose bytes there are all
// zero needs no memory (it reads zero without). The first city run of 05/12/2026 gave memory to 3.2 of
// the 3.6 GiB while the game loaded, most of it for zeros.
void MakeResident(State& s, u64 offset, u64 bytes, bool zero_stays = false, const char* why = "?") {
    if (!s.sparse || bytes == 0 || offset >= s.memory_size) {
        return;
    }
    const u64 end = std::min(offset + bytes, s.memory_size);
    const u64 first = offset / s.sparse_block, last = (end - 1) / s.sparse_block;
    bool all = true;
    for (u64 b = first; b <= last && all; ++b) {
        all = s.resident[b] == 1;
    }
    if (all) {
        return;
    }
    static const bool test = Config::Get().gpu_mirror_sparse_test;
    if (test) {
        ++s.sparse_missed; // the proof: what is written there now is lost on the card
        return;
    }
    if (s.sparse_failed_at != 0 && GetTickCount64() - s.sparse_failed_at < 5'000) {
        // The card had no room a moment ago: the write is lost on the card for now; the block is
        // owed and filled from the game's pages once memory comes back (FollowCardMemory). The
        // Julgador's review of 05/12/2026: without this the bytes stayed zero until the game wrote
        // that page again, which for fixed data may be never.
        ++s.sparse_missed;
        for (u64 b = first; b <= last; ++b) {
            if (s.resident[b] == 0) {
                s.resident[b] = 2;
                ++s.sparse_owed;
            }
        }
        return;
    }
    std::vector<u32> blocks;
    for (u64 b = first; b <= last; ++b) {
        if (s.resident[b] != 1 && !(zero_stays && GameBlockZero(s, b))) {
            blocks.push_back(static_cast<u32>(b));
        }
    }
    if (blocks.empty()) {
        return;
    }
    if (blocks.size() >= 256) { // a large one: say what asked
        LOG_INFO(kLog, "gpu_mirror_sparse: %zu blocks (%llu MiB) at %#llx..%#llx get card memory for %s", blocks.size(),
                 static_cast<unsigned long long>(blocks.size() * s.sparse_block) >> 20, s.memory_base + offset,
                 s.memory_base + offset + bytes, why);
    }
    LARGE_INTEGER start, stop, frequency;
    QueryPerformanceCounter(&start);
    DrainSender(s);
    Vk::vkQueueWaitIdle(s.g->queue);
    BindBlocks(s, s.memory, blocks); // those that got memory are filled, also when the card ran out partway
    for (const u32 b : blocks) {
        if (s.resident[b] == 0) {
            s.resident[b] = 2; // owed: filled once memory comes back
            ++s.sparse_owed;
        }
    }
    std::vector<VkBufferCopy> parts;
    for (const u32 b : blocks) {
        if (s.resident[b] != 1) {
            continue;
        }
        const u64 at = static_cast<u64>(b) * s.sparse_block;
        parts.push_back(VkBufferCopy{at, at, std::min(s.sparse_block, s.memory_size - at)});
    }
    if (!parts.empty()) {
        VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        Vk::vkResetCommandBuffer(s.side, 0);
        Vk::vkBeginCommandBuffer(s.side, &begin);
        Vk::vkCmdCopyBuffer(s.side, s.host_memory, s.memory, static_cast<u32>(parts.size()), parts.data());
        Vk::vkEndCommandBuffer(s.side);
        SubmitAndWait(s, s.side, nullptr);
    }
    QueryPerformanceCounter(&stop);
    QueryPerformanceFrequency(&frequency);
    ++s.sparse_times;
    s.sparse_added += blocks.size();
    s.sparse_ms += static_cast<double>(stop.QuadPart - start.QuadPart) * 1000.0 / static_cast<double>(frequency.QuadPart);
}

// Hands the card the part of the game's memory the game marked as visible to the GPU.
bool EnsureMemory(State& s) {
    if (s.memory != VK_NULL_HANDLE) {
        return true;
    }
    if (s.memory_failed) {
        return false;
    }
    u64 low = ~0ull, high = 0, total = 0;
    for (const Kernel::Memory::Mapping& mapping : Kernel::Memory::All()) {
        if (mapping.reserved_only ||
            (mapping.prot & (Kernel::Memory::kProtGpuRead | Kernel::Memory::kProtGpuWrite)) == 0) {
            continue;
        }
        low = mapping.address < low ? mapping.address : low;
        high = mapping.address + mapping.size > high ? mapping.address + mapping.size : high;
        total += mapping.size;
    }
    if (high == 0) {
        return false; // the game has not mapped any yet
    }
    const Graphics& g = *s.g;
    const auto fail = [&](const char* what, VkResult result) {
        LOG_ERROR(kLog, "the game's memory could not be handed to the card: %s (%s)", what,
                  Vk::ResultName(result));
        s.memory_failed = true;
        return false;
    };
    const u64 size = high - low;
    if (total != size || size > 0xFFFF0000ull || low % g.host_pointer_alignment != 0 ||
        size % g.host_pointer_alignment != 0) {
        LOG_ERROR(kLog, "GPU-visible memory %#llx..%#llx (%llu MiB mapped) does not fit one buffer",
                  low, high, total >> 20);
        s.memory_failed = true;
        return false;
    }
    const VkExternalMemoryHandleTypeFlagBits kind = VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT;
    VkExternalMemoryBufferCreateInfo external{VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO};
    external.handleTypes = kind;
    VkBufferCreateInfo info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    info.pNext = &external;
    info.size = size;
    info.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT |
                 VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    VkBuffer buffer = VK_NULL_HANDLE;
    VkResult result = Vk::vkCreateBuffer(g.device, &info, nullptr, &buffer);
    if (result != VK_SUCCESS) {
        return fail("vkCreateBuffer", result);
    }
    VkMemoryHostPointerPropertiesEXT host{VK_STRUCTURE_TYPE_MEMORY_HOST_POINTER_PROPERTIES_EXT};
    result = Vk::vkGetMemoryHostPointerPropertiesEXT(g.device, kind, reinterpret_cast<void*>(low), &host);
    if (result != VK_SUCCESS) {
        return fail("vkGetMemoryHostPointerPropertiesEXT", result);
    }
    VkMemoryRequirements needs{};
    Vk::vkGetBufferMemoryRequirements(g.device, buffer, &needs);
    const u32 type = MemoryType(g, needs.memoryTypeBits & host.memoryTypeBits, 0);
    if (type == ~0u || needs.size > size) {
        return fail("no memory type takes it", VK_ERROR_FEATURE_NOT_PRESENT);
    }
    VkImportMemoryHostPointerInfoEXT import{VK_STRUCTURE_TYPE_IMPORT_MEMORY_HOST_POINTER_INFO_EXT};
    import.handleType = kind;
    import.pHostPointer = reinterpret_cast<void*>(low);
    VkMemoryAllocateInfo allocate{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    allocate.pNext = &import;
    allocate.allocationSize = size;
    allocate.memoryTypeIndex = type;
    VkDeviceMemory block = VK_NULL_HANDLE;
    const ULONGLONG start = GetTickCount64();
    result = Vk::vkAllocateMemory(g.device, &allocate, nullptr, &block);
    if (result != VK_SUCCESS) {
        return fail("vkAllocateMemory with the game's pages", result);
    }
    result = Vk::vkBindBufferMemory(g.device, buffer, block, 0);
    if (result != VK_SUCCESS) {
        return fail("vkBindBufferMemory", result);
    }
    s.host_memory = buffer;
    s.memory = buffer;
    s.memory_base = low;
    s.memory_size = size;
    LOG_INFO(kLog, "the card now sees the game's memory %#llx..%#llx (%llu MiB) directly, set up "
                   "in %llu ms",
             low, high, size >> 20, GetTickCount64() - start);

    // Reading the game's pages from the card goes over the bus and is slow (a draw's vertices,
    // every constant a pixel reads). So programs read a copy inside the card's own memory, kept
    // current page by page from Windows' notes of what the game wrote (SyncMemory).
    if (Config::Get().gpu_mirror && AddrSpace::TracksWrites()) {
        const ULONGLONG copy_start = GetTickCount64();
        VkBufferCreateInfo copy_info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        copy_info.size = size;
        copy_info.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT |
                          VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
        copy_info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        // gpu_mirror_sparse: not while recording or playing a replay (it puts the whole copy back).
        const bool sparse = g.sparse_mirror && Config::Get().gpu_mirror_sparse && Config::Get().replay.empty() &&
                            Config::Get().replay_record.empty();
        if (sparse) {
            copy_info.flags = VK_BUFFER_CREATE_SPARSE_BINDING_BIT | VK_BUFFER_CREATE_SPARSE_RESIDENCY_BIT;
        }
        VkBuffer copy = VK_NULL_HANDLE;
        VkDeviceMemory copy_block = VK_NULL_HANDLE;
        bool made = Vk::vkCreateBuffer(g.device, &copy_info, nullptr, &copy) == VK_SUCCESS;
        if (made && sparse) {
            Vk::vkGetBufferMemoryRequirements(g.device, copy, &needs);
            // Before the scan (review of 05/12/2026): a block written after the scan keeps its mark and
            // gets memory at the next look; cleared after it, the write was lost on the card.
            AddrSpace::ForgetWrittenPages(low, size);
            made = StartSparse(s, copy, needs, low, size);
        } else if (made) {
            Vk::vkGetBufferMemoryRequirements(g.device, copy, &needs);
            VkMemoryAllocateInfo local{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
            local.allocationSize = needs.size;
            local.memoryTypeIndex = MemoryType(g, needs.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
            made = local.memoryTypeIndex != ~0u &&
                   Vk::vkAllocateMemory(g.device, &local, nullptr, &copy_block) == VK_SUCCESS &&
                   Vk::vkBindBufferMemory(g.device, copy, copy_block, 0) == VK_SUCCESS;
        }
        if (made) {
            if (!s.sparse) {
                AddrSpace::ForgetWrittenPages(low, size); // what is written from here on is copied later
            }
            VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
            begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
            Vk::vkResetCommandBuffer(s.sync, 0);
            Vk::vkBeginCommandBuffer(s.sync, &begin);
            if (s.sparse) { // the blocks with data only
                std::vector<VkBufferCopy> parts;
                for (size_t b = 0; b < s.resident.size(); ++b) {
                    if (s.resident[b] != 1) {
                        continue;
                    }
                    const u64 at = b * s.sparse_block;
                    const u64 bytes = std::min(s.sparse_block, size - at);
                    if (!parts.empty() && parts.back().srcOffset + parts.back().size == at) {
                        parts.back().size += bytes;
                    } else {
                        parts.push_back(VkBufferCopy{at, at, bytes});
                    }
                }
                if (!parts.empty()) {
                    Vk::vkCmdCopyBuffer(s.sync, buffer, copy, static_cast<u32>(parts.size()), parts.data());
                }
            } else {
                const VkBufferCopy whole{0, 0, size};
                Vk::vkCmdCopyBuffer(s.sync, buffer, copy, 1, &whole);
            }
            Vk::vkEndCommandBuffer(s.sync);
            made = SubmitAndWait(s, s.sync, nullptr);
        }
        if (!made) {
            s.sparse = false; // programs read the game's pages: no block of the copy is in use
        }
        if (made) {
            s.memory = copy;
            s.chunk_heat.assign((size + kSyncChunk - 1) / kSyncChunk, 0);
            s.chunk_asked.assign(s.chunk_heat.size(), 0);
            if (Config::Get().gpu_look_audit) {
                s.chunk_asked_frame.assign(s.chunk_heat.size(), 0);
                s.chunk_texture_frame.assign(s.chunk_heat.size(), 0);
            }
            if (Config::Get().gpu_touch_audit) {
                s.chunk_audit.assign(s.chunk_heat.size(), 0);
            }
            s.chunk_written.assign(s.chunk_heat.size(), 0);
            // gpu_queue_census: Touch notes what a part reads on this thread only.
            s.census = Config::Get().gpu_queue_census && !Config::Get().gpu_touch_thread;
            if (Config::Get().gpu_queue_census && !s.census) {
                LOG_WARN(kLog, "gpu_queue_census needs gpu_touch_thread=0 (what draws read is noted on this thread): off");
            }
            LOG_INFO(kLog, "programs read a copy of that memory inside the card (%llu MiB, made in %llu ms)",
                     size >> 20, GetTickCount64() - copy_start);
        } else {
            LOG_WARN(kLog, "the card has no room for a copy of the game's memory (%llu MiB): programs read "
                           "the game's pages over the bus, which is slow",
                     size >> 20);
        }
    }
    // The flags programs set where they write the copy (gcn_spirv.h), and a place the renderer
    // can read them from.
    s.written_pieces = (size / 4 + Gcn::kWrittenPieceWords - 1) / Gcn::kWrittenPieceWords;
    VkBufferCreateInfo flags_info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    flags_info.size = 4ull * s.written_pieces;
    flags_info.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT |
                       VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    flags_info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    VkDeviceMemory flags_block = VK_NULL_HANDLE;
    void* flags_data = nullptr;
    VkMemoryAllocateInfo flags_memory{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    bool flags_made = Vk::vkCreateBuffer(g.device, &flags_info, nullptr, &s.written_flags) == VK_SUCCESS;
    if (flags_made) {
        Vk::vkGetBufferMemoryRequirements(g.device, s.written_flags, &needs);
        flags_memory.allocationSize = needs.size;
        flags_memory.memoryTypeIndex = MemoryType(g, needs.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        flags_made = flags_memory.memoryTypeIndex != ~0u &&
                     Vk::vkAllocateMemory(g.device, &flags_memory, nullptr, &flags_block) == VK_SUCCESS &&
                     Vk::vkBindBufferMemory(g.device, s.written_flags, flags_block, 0) == VK_SUCCESS &&
                     CreateHostBuffer(s, flags_info.size, VK_BUFFER_USAGE_TRANSFER_DST_BIT, &s.written_flags_read,
                                      &flags_data, true);
    }
    if (flags_made) { // the line bytes, one per 64 bytes of the memory
        VkBufferCreateInfo lines_info = flags_info;
        lines_info.size = ((size / 64 + 3) & ~3ull) + 4 * 64; // whole words, and a piece's worth spare
        lines_info.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        VkDeviceMemory lines_block = VK_NULL_HANDLE;
        flags_made = Vk::vkCreateBuffer(g.device, &lines_info, nullptr, &s.written_lines) == VK_SUCCESS;
        if (flags_made) {
            VkMemoryRequirements lines_needs{};
            Vk::vkGetBufferMemoryRequirements(g.device, s.written_lines, &lines_needs);
            VkMemoryAllocateInfo lines_memory{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
            lines_memory.allocationSize = lines_needs.size;
            lines_memory.memoryTypeIndex =
                MemoryType(g, lines_needs.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
            flags_made = lines_memory.memoryTypeIndex != ~0u &&
                         Vk::vkAllocateMemory(g.device, &lines_memory, nullptr, &lines_block) == VK_SUCCESS &&
                         Vk::vkBindBufferMemory(g.device, s.written_lines, lines_block, 0) == VK_SUCCESS;
        }
    }
    if (flags_made) {
        s.written_flags_data = static_cast<const u32*>(flags_data);
        VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        Vk::vkResetCommandBuffer(s.sync, 0);
        Vk::vkBeginCommandBuffer(s.sync, &begin);
        Vk::vkCmdFillBuffer(s.sync, s.written_flags, 0, VK_WHOLE_SIZE, 0);
        Vk::vkCmdFillBuffer(s.sync, s.written_lines, 0, VK_WHOLE_SIZE, 0);
        Vk::vkEndCommandBuffer(s.sync);
        flags_made = SubmitAndWait(s, s.sync, nullptr);
    }
    if (!flags_made) {
        return fail("the flags of written memory", VK_ERROR_OUT_OF_DEVICE_MEMORY);
    }
    const VkDescriptorBufferInfo ranges[4] = {{s.memory, 0, VK_WHOLE_SIZE},
                                              {s.host_memory, 0, VK_WHOLE_SIZE},
                                              {s.written_flags, 0, VK_WHOLE_SIZE},
                                              {s.written_lines, 0, VK_WHOLE_SIZE}};
    VkWriteDescriptorSet writes[4] = {};
    for (u32 n = 0; n < 4; ++n) {
        writes[n].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        writes[n].dstSet = s.memory_set;
        writes[n].dstBinding = n == 0 ? 0 : n + 1;
        writes[n].descriptorCount = 1;
        writes[n].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        writes[n].pBufferInfo = &ranges[n];
    }
    Vk::vkUpdateDescriptorSets(g.device, 4, writes, 0, nullptr);
    // The card copies back only the lines programs wrote, which needs the line bytes (8-bit
    // stores); without them the copy back is the older one, after each batch.
    if (s.memory != s.host_memory && Config::Get().gpu_copy_back_on_card && g.byte_stores) {
        const VkShaderModule module = CreateModule(s, BuildCopyBackProgram());
        if (module != VK_NULL_HANDLE) {
            VkComputePipelineCreateInfo info{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
            info.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
            info.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
            info.stage.module = module;
            info.stage.pName = "main";
            info.layout = s.layout;
            if (Vk::vkCreateComputePipelines(g.device, VK_NULL_HANDLE, 1, &info, nullptr, &s.copy_back_pipeline) !=
                VK_SUCCESS) {
                s.copy_back_pipeline = VK_NULL_HANDLE;
            }
            Vk::vkDestroyShaderModule(g.device, module, nullptr);
        }
        LOG_INFO(kLog, "what compute programs write is copied back to the game's pages %s",
                 s.copy_back_pipeline != VK_NULL_HANDLE ? "by the card, inside each batch, line by line"
                                                       : "after each batch");
    }
    Gcn::SetLineFlags(s.copy_back_pipeline != VK_NULL_HANDLE);
    Gcn::SetClipDistance(s.g->clip_distance);
    Gcn::SetVertexStores(s.g->vertex_stores);
    if (!s.g->vertex_stores) {
        LOG_WARN(kLog, "this card does not let vertex programs write memory: the one of the game that does "
                       "(63DC0A0C, the mission Heaven's Hellfire) is not translated");
    }
    if (!s.g->clip_distance) {
        LOG_WARN(kLog, "this card cannot cut at a user clip plane: the water's reflections show what is under it");
    }
    // Indirect draws of quads: the scratch buffer (on the card), the fixed pattern (written once)
    // and the program. Without them such draws are left out.
    VkBufferCreateInfo scratch_info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    scratch_info.size = 4ull * (kQuadArgsWords + kQuadScratchIndices);
    scratch_info.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT |
                         VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT;
    scratch_info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    VkDeviceMemory scratch_block = VK_NULL_HANDLE;
    bool quads_made = Vk::vkCreateBuffer(g.device, &scratch_info, nullptr, &s.quad_scratch) == VK_SUCCESS;
    if (quads_made) {
        VkMemoryRequirements scratch_needs{};
        Vk::vkGetBufferMemoryRequirements(g.device, s.quad_scratch, &scratch_needs);
        VkMemoryAllocateInfo scratch_memory{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        scratch_memory.allocationSize = scratch_needs.size;
        scratch_memory.memoryTypeIndex =
            MemoryType(g, scratch_needs.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        quads_made = scratch_memory.memoryTypeIndex != ~0u &&
                     Vk::vkAllocateMemory(g.device, &scratch_memory, nullptr, &scratch_block) == VK_SUCCESS &&
                     Vk::vkBindBufferMemory(g.device, s.quad_scratch, scratch_block, 0) == VK_SUCCESS;
    }
    void* pattern_data = nullptr;
    quads_made = quads_made && CreateHostBuffer(s, 24ull * kQuadPatternQuads, VK_BUFFER_USAGE_INDEX_BUFFER_BIT,
                                                &s.quad_pattern, &pattern_data);
    if (quads_made) {
        u32* pattern = static_cast<u32*>(pattern_data);
        const u32 order[6] = {0, 1, 2, 0, 2, 3};
        for (u32 q = 0; q < kQuadPatternQuads; ++q) {
            for (u32 k = 0; k < 6; ++k) {
                pattern[6 * q + k] = 4 * q + order[k];
            }
        }
        const VkDescriptorBufferInfo scratch_range{s.quad_scratch, 0, VK_WHOLE_SIZE};
        VkWriteDescriptorSet scratch_write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        scratch_write.dstSet = s.memory_set;
        scratch_write.dstBinding = 5;
        scratch_write.descriptorCount = 1;
        scratch_write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        scratch_write.pBufferInfo = &scratch_range;
        Vk::vkUpdateDescriptorSets(g.device, 1, &scratch_write, 0, nullptr);
        const VkShaderModule module = CreateModule(s, BuildQuadProgram());
        if (module != VK_NULL_HANDLE) {
            VkComputePipelineCreateInfo info{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
            info.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
            info.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
            info.stage.module = module;
            info.stage.pName = "main";
            info.layout = s.layout;
            if (Vk::vkCreateComputePipelines(g.device, VK_NULL_HANDLE, 1, &info, nullptr, &s.quad_pipeline) !=
                VK_SUCCESS) {
                s.quad_pipeline = VK_NULL_HANDLE;
            }
            Vk::vkDestroyShaderModule(g.device, module, nullptr);
        }
    }
    if (s.quad_pipeline == VK_NULL_HANDLE) {
        LOG_WARN(kLog, "indirect draws of quads cannot be made into triangles on the card: they are left out");
    }
    // gpu_card_textures: the de-tiling buffer (on the card) and its program. Binding 6 always
    // gets a buffer (the quads' scratch when this one cannot be made): every binding of the set
    // has to hold one.
    VkBufferCreateInfo detile_info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    detile_info.size = kDetileBytes;
    detile_info.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
    detile_info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    bool detile_made = Config::Get().gpu_card_textures &&
                       Vk::vkCreateBuffer(g.device, &detile_info, nullptr, &s.detile_buffer) == VK_SUCCESS;
    if (detile_made) {
        VkMemoryRequirements needs{};
        Vk::vkGetBufferMemoryRequirements(g.device, s.detile_buffer, &needs);
        VkMemoryAllocateInfo allocate{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        allocate.allocationSize = needs.size;
        allocate.memoryTypeIndex = MemoryType(g, needs.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        VkDeviceMemory block = VK_NULL_HANDLE;
        detile_made = allocate.memoryTypeIndex != ~0u &&
                      Vk::vkAllocateMemory(g.device, &allocate, nullptr, &block) == VK_SUCCESS &&
                      Vk::vkBindBufferMemory(g.device, s.detile_buffer, block, 0) == VK_SUCCESS;
    }
    {
        const VkDescriptorBufferInfo range{detile_made ? s.detile_buffer : s.quad_scratch, 0, VK_WHOLE_SIZE};
        VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        write.dstSet = s.memory_set;
        write.dstBinding = 6;
        write.descriptorCount = 1;
        write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        write.pBufferInfo = &range;
        if (range.buffer != VK_NULL_HANDLE) {
            Vk::vkUpdateDescriptorSets(g.device, 1, &write, 0, nullptr);
        }
    }
    if (detile_made) {
        const VkShaderModule module = CreateModule(s, BuildDetileProgram());
        if (module != VK_NULL_HANDLE) {
            VkComputePipelineCreateInfo info{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
            info.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
            info.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
            info.stage.module = module;
            info.stage.pName = "main";
            info.layout = s.layout;
            if (Vk::vkCreateComputePipelines(g.device, VK_NULL_HANDLE, 1, &info, nullptr, &s.detile_pipeline) !=
                VK_SUCCESS) {
                s.detile_pipeline = VK_NULL_HANDLE;
            }
            Vk::vkDestroyShaderModule(g.device, module, nullptr);
        }
    }
    LOG_INFO(kLog, "textures put in row order %s",
             s.detile_pipeline != VK_NULL_HANDLE ? "by the card (gpu_card_textures)" : "by the processor");
    StartPrepare(s); // the translator's settings are final now (SetLineFlags above)
    return true;
}

void BeginRecording(State& s);
void EndScope(State& s);
void QueueScan(State& s, const std::vector<VkBufferCopy>& regions);
void ComputeBarrier(State& s);

// The buffers a recording takes room from as it goes (the staging of the written pages, the
// quads' indices and arguments) are two halves: a frame takes from one, the next frame from the
// other, so that a frame can be recorded while the card still reads what the frame before it put
// there (PresentAhead). Each "used" mark is a place in the whole buffer, inside the current half.
u64 StageBase(const State& s) { return s.half * (kStageBytes / 2); }
u64 StageLimit(const State& s) { return StageBase(s) + kStageBytes / 2; }
u32 QuadIndexBase(const State& s) { return s.half * (kQuadIndexWords / 2); }
u32 QuadIndexLimit(const State& s) { return QuadIndexBase(s) + kQuadIndexWords / 2; }
u32 QuadArgsBase(const State& s) { return s.half * (kQuadArgsWords / 2); }
u32 QuadArgsLimit(const State& s) { return QuadArgsBase(s) + kQuadArgsWords / 2; }
u32 QuadScratchBase(const State& s) { return s.half * (kQuadScratchIndices / 2); }
u32 QuadScratchLimit(const State& s) { return QuadScratchBase(s) + kQuadScratchIndices / 2; }

// An indirect draw of quads (DrawOne): BuildQuadProgram turns each of its draws into an indexed
// draw of triangles, on the card, just before it (outside the draw's scope). The new arguments'
// places go to State::quad_draw_args. False when there is no room or no program.
// Closes a run of copies and fills the card makes for the command stream (CardCopy): everything
// after this on the queue reads what they wrote, however it reads it. Called before any other work
// is recorded in the batch: draws, dispatches, the quads' expansion, the batch's end.
void EndCopyRun(State& s) {
    if (!s.copy_run) {
        return;
    }
    s.copy_run = false;
    if (!s.recording) {
        return;
    }
    EndScope(s);
    VkMemoryBarrier after{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    after.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    after.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_UNIFORM_READ_BIT |
                          VK_ACCESS_INDIRECT_COMMAND_READ_BIT | VK_ACCESS_INDEX_READ_BIT |
                          VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT |
                          VK_ACCESS_TRANSFER_WRITE_BIT;
    Vk::vkCmdPipelineBarrier(Direct(s), VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1,
                             &after, 0, nullptr, 0, nullptr);
}

bool ExpandIndirectQuads(State& s, u64 index_address, u32 index_bytes) {
    EndCopyRun(s);
    s.quad_draw_args.clear();
    const bool indexed = s.indirect_indexed;
    const u32 most = indexed ? s.index_max / 4 : kQuadPatternQuads;
    if (s.quad_pipeline == VK_NULL_HANDLE || most == 0 ||
        s.quad_args_used + 5 * s.indirect_count > QuadArgsLimit(s) ||
        (indexed && s.quad_scratch_indices_used + 6ull * most * s.indirect_count > QuadScratchLimit(s))) {
        return false;
    }
    if (!s.recording) {
        BeginRecording(s);
    }
    EndScope(s);
    ComputeBarrier(s); // the arguments may come from a dispatch just before
    Vk::vkCmdBindPipeline(Direct(s), VK_PIPELINE_BIND_POINT_COMPUTE, s.quad_pipeline);
    Vk::vkCmdBindDescriptorSets(Direct(s), VK_PIPELINE_BIND_POINT_COMPUTE, s.layout, 0, 1, &s.memory_set, 0,
                                nullptr);
    for (u32 n = 0; n < s.indirect_count; ++n) {
        const u64 args = s.indirect_args + static_cast<u64>(n) * s.indirect_stride;
        const u32 constants[6] = {static_cast<u32>((args - s.memory_base) / 4), indexed ? index_bytes : 0,
                                  indexed ? static_cast<u32>(index_address - s.memory_base) : 0, s.quad_args_used,
                                  kQuadArgsWords + s.quad_scratch_indices_used, most};
        Vk::vkCmdPushConstants(Direct(s), s.layout, kAllStages, 0, sizeof(constants), constants);
        Vk::vkCmdDispatch(Direct(s), indexed ? (most + 63) / 64 : 1, 1, 1);
        s.quad_draw_args.push_back(s.quad_args_used);
        s.quad_args_used += 5;
        if (indexed) {
            s.quad_scratch_indices_used += 6 * most;
        }
    }
    VkMemoryBarrier barrier{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    barrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
    barrier.dstAccessMask = VK_ACCESS_INDIRECT_COMMAND_READ_BIT | VK_ACCESS_INDEX_READ_BIT;
    Vk::vkCmdPipelineBarrier(Direct(s), VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                             VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT | VK_PIPELINE_STAGE_VERTEX_INPUT_BIT, 0, 1, &barrier,
                             0, nullptr, 0, nullptr);
    s.quad_draw_indexed = indexed;
    return true;
}

// gpu_card_textures: whether the texture of `job` can be put in row order on the card in the
// batch being recorded: the de-tiling program exists, the texture's bytes lie in the memory the
// card keeps a copy of, and the batch's part of the de-tiling buffer has room for its levels.
bool CardTextureFits(const State& s, const Textures::Setup::CardJob& job) {
    return s.detile_pipeline != VK_NULL_HANDLE && s.memory != VK_NULL_HANDLE && !s.broken &&
           job.address >= s.memory_base && job.address + job.total <= s.memory_base + s.memory_size &&
           (job.address - s.memory_base) % 4 == 0 && job.out_bytes <= kDetileBytes - s.detile_used;
}

// Records into the batch, ahead of the draw that asks for the texture: its levels put in row
// order from the card's copy of the game's memory into the de-tiling buffer (BuildDetileProgram),
// then copied into its new image, which ends ready to be read. The pages of its bytes are asked
// about before the batch goes to the card, quiet or hot (must_look): the copy then holds what the
// game wrote there before now.
void RecordCardTexture(State& s, const Textures::Setup::CardJob& job) {
    if (!s.recording) {
        BeginRecording(s);
    }
    EndCopyRun(s);
    EndScope(s);
    State::Batch& batch = s.batches[s.batch];
    if (Config::Get().moment_report) {
        ++batch.card_pending;
    }
    u32 query = kTextureQueries;
    if (job.trace) {
        if (batch.card_textures.empty() && s.g->timestamp_period > 0.0f) {
            if (batch.texture_pool == VK_NULL_HANDLE) {
                VkQueryPoolCreateInfo info{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
                info.queryType = VK_QUERY_TYPE_TIMESTAMP;
                info.queryCount = kTextureQueries;
                if (Vk::vkCreateQueryPool(s.g->device, &info, nullptr, &batch.texture_pool) != VK_SUCCESS) {
                    batch.texture_pool = VK_NULL_HANDLE;
                }
            }
            if (batch.texture_pool != VK_NULL_HANDLE) {
                Vk::vkCmdResetQueryPool(Direct(s), batch.texture_pool, 0, kTextureQueries);
            }
        }
        if (batch.texture_pool != VK_NULL_HANDLE && batch.card_textures.size() < kTextureQueries / 2) {
            query = static_cast<u32>(batch.card_textures.size() * 2);
        }
        batch.card_textures.push_back({job.trace, query});
    }
    if (s.memory != s.host_memory) {
        s.must_look.push_back({job.address - s.memory_base, job.address - s.memory_base + job.total});
    }
    // What came before in the queue has written the copy of the memory, and is done reading the
    // de-tiling buffer (copies of textures before this one, in this batch or the ones before).
    VkMemoryBarrier before{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    before.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
    before.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
    Vk::vkCmdPipelineBarrier(Direct(s), VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0,
                             1, &before, 0, nullptr, 0, nullptr);
    Vk::vkCmdBindPipeline(Direct(s), VK_PIPELINE_BIND_POINT_COMPUTE, s.detile_pipeline);
    Vk::vkCmdBindDescriptorSets(Direct(s), VK_PIPELINE_BIND_POINT_COMPUTE, s.layout, 0, 1, &s.memory_set, 0,
                                nullptr);
    std::vector<VkBufferImageCopy> regions;
    if (query < kTextureQueries) {
        Vk::vkCmdWriteTimestamp(Direct(s), VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, batch.texture_pool, query);
    }
    u64 at = s.detile_used;
    for (u32 n = 0; n < static_cast<u32>(job.levels.size()); ++n) {
        const Textures::Setup::CardLevel& level = job.levels[n];
        const u64 bytes = static_cast<u64>(level.columns) * level.rows * job.element_bytes;
        for (u32 layer = 0; layer < job.layers; ++layer) {
            const u32 constants[7] = {
                static_cast<u32>((job.address - s.memory_base + level.offset + level.size * layer) / 4),
                static_cast<u32>(at / 4), level.columns, level.rows, level.stored_columns, job.element_bytes / 4,
                job.tiled ? 1u : 0u};
            Vk::vkCmdPushConstants(Direct(s), s.layout, kAllStages, 0, sizeof(constants), constants);
            Vk::vkCmdDispatch(Direct(s), (level.columns + 7) / 8, (level.rows + 7) / 8, 1);
            VkBufferImageCopy region{};
            region.bufferOffset = at;
            region.bufferRowLength = level.columns * job.block;
            region.bufferImageHeight = level.rows * job.block;
            region.imageSubresource = VkImageSubresourceLayers{VK_IMAGE_ASPECT_COLOR_BIT, n, layer, 1};
            region.imageExtent = VkExtent3D{level.width, level.height, 1};
            regions.push_back(region);
            at += (bytes + 15) & ~15ull;
        }
    }
    s.detile_used = at;
    if (query < kTextureQueries) {
        Vk::vkCmdWriteTimestamp(Direct(s), VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, batch.texture_pool, query + 1);
    }
    VkMemoryBarrier written{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    written.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
    written.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    VkImageMemoryBarrier image{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    image.srcAccessMask = 0;
    image.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    image.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    image.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    image.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    image.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    image.image = job.image;
    image.subresourceRange =
        VkImageSubresourceRange{VK_IMAGE_ASPECT_COLOR_BIT, 0, VK_REMAINING_MIP_LEVELS, 0, VK_REMAINING_ARRAY_LAYERS};
    Vk::vkCmdPipelineBarrier(Direct(s), VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1,
                             &written, 0, nullptr, 1, &image);
    Vk::vkCmdCopyBufferToImage(Direct(s), s.detile_buffer, job.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                               static_cast<u32>(regions.size()), regions.data());
    image.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    image.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    image.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    image.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    Vk::vkCmdPipelineBarrier(Direct(s), VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0,
                             nullptr, 0, nullptr, 1, &image);
}

// The draws (or dispatches) of a pass this frame: pass numbers are small and dense, so a list by
// number, not a tree (it was a tree searched once per draw).
u32& PassWork(State& s, u32 pass, bool compute) {
    std::vector<u32>& work = s.pass_work[compute ? 1 : 0];
    if (pass >= work.size()) {
        work.resize(pass + 64, 0u);
    }
    return work[pass];
}

// Which list a part goes on: the parts asked about (kSideReal), or, with gpu_touch_audit, the
// parts the other way of finding a draw's reads would ask about (kSideOther), only counted.
constexpr u8 kSideReal = 1, kSideOther = 2, kSideBoth = 3;

// Notes that programs about to run can read `bytes` of the game's memory at `start`: parts of it
// that count as quiet are asked about before the next batch goes to the card (SyncMemory), so
// data the game wrote just now and uses at once is in the card's copy in time.
// gpu_queue_census: a range read or written by the batch being recorded, in the part (ring or drawing)
// that is recording now.
void CensusNote(State& s, bool write, u64 offset, u64 bytes) {
    if (!s.census || bytes == 0 || offset >= s.memory_size) {
        return;
    }
    const bool ring_began = !s.census_ring.reads.empty() || !s.census_ring.writes.empty() || !s.census_ring.uploads.empty();
    State::CensusPart& part = s.in_ring ? s.census_ring : ring_began ? s.census_drawing_after : s.census_drawing;
    std::vector<State::CensusRange>& list = write ? part.writes : part.reads;
    if (list.size() >= 4096) {
        part.overflow = true; // counted as a conflict with everything (as kam0n4ik's overflow)
        return;
    }
    list.push_back({offset, std::min(offset + bytes, s.memory_size)});
}

// The ranges rounded out to `unit`, sorted and joined.
std::vector<State::CensusRange> CensusRound(const std::vector<State::CensusRange>& in, u64 unit) {
    std::vector<State::CensusRange> out;
    out.reserve(in.size());
    for (const State::CensusRange& r : in) {
        out.push_back({r.start / unit * unit, (r.end + unit - 1) / unit * unit});
    }
    std::sort(out.begin(), out.end(), [](const auto& a, const auto& b) { return a.start < b.start; });
    size_t last = 0;
    for (size_t i = 1; i < out.size(); ++i) {
        if (out[i].start <= out[last].end) {
            out[last].end = std::max(out[last].end, out[i].end);
        } else {
            out[++last] = out[i];
        }
    }
    out.resize(out.empty() ? 0 : last + 1);
    return out;
}

// The first place two sorted, joined lists meet, or ~0.
u64 CensusMeet(const std::vector<State::CensusRange>& a, const std::vector<State::CensusRange>& b) {
    size_t i = 0, j = 0;
    while (i < a.size() && j < b.size()) {
        if (a[i].end <= b[j].start) {
            ++i;
        } else if (b[j].end <= a[i].start) {
            ++j;
        } else {
            return std::max(a[i].start, b[j].start);
        }
    }
    return ~0ull;
}

// gpu_queue_census: a batch was sent. Its ring part is checked against the drawing still on the card
// (earlier batches the timeline has not reached, and this batch's own drawing part, recorded before
// it on the one queue): would it have to wait for any of it on a second queue?
void CensusSent(State& s, u64 value) {
    const auto round_both = [](const State::CensusPart& part, u64 unit, std::vector<State::CensusRange>* any,
                               std::vector<State::CensusRange>* writes) {
        std::vector<State::CensusRange> all = part.reads, written = part.writes;
        written.insert(written.end(), part.uploads.begin(), part.uploads.end());
        all.insert(all.end(), written.begin(), written.end());
        *any = CensusRound(all, unit);
        *writes = CensusRound(written, unit);
    };
    u64 reached = 0;
    if (s.timeline != VK_NULL_HANDLE) {
        Vk::vkGetSemaphoreCounterValue(s.g->device, s.timeline, &reached);
    }
    while (!s.census_flying.empty() && s.census_flying.front().value <= reached) {
        s.census_flying.pop_front();
    }
    State::CensusBatch drawing; // the drawing recorded before the ring's work: what the ring part is checked against
    drawing.value = value;
    drawing.frame = s.frame;
    drawing.drawing_unknown = s.census_drawing.unknown || s.census_drawing.overflow;
    round_both(s.census_drawing, 4096, &drawing.drawing_page_any, &drawing.drawing_page_writes);
    round_both(s.census_drawing, kSyncChunk, &drawing.drawing_chunk_any, &drawing.drawing_chunk_writes);
    drawing.drawing_page_program_writes = CensusRound(s.census_drawing.writes, 4096);
    drawing.drawing_page_uploads = CensusRound(s.census_drawing.uploads, 4096);
    // Kinds, by page (the Julgador and the research, 06/12/2026: the first census mixed the port's own
    // upload hazard with the game's dependencies).
    const std::vector<State::CensusRange> ring_program_writes = CensusRound(s.census_ring.writes, 4096);
    const std::vector<State::CensusRange> ring_reads = CensusRound(s.census_ring.reads, 4096);
    const std::vector<State::CensusRange> ring_uploads = CensusRound(s.census_ring.uploads, 4096);
    const bool ring = !s.census_ring.reads.empty() || !s.census_ring.writes.empty() || !s.census_ring.uploads.empty();
    if (ring) {
        ++s.census_count[0];
        std::vector<State::CensusRange> ring_page_any, ring_page_writes, ring_chunk_any, ring_chunk_writes;
        round_both(s.census_ring, 4096, &ring_page_any, &ring_page_writes);
        round_both(s.census_ring, kSyncChunk, &ring_chunk_any, &ring_chunk_writes);
        bool by_page = false, by_chunk = false, unknown = s.census_ring.unknown || s.census_ring.overflow;
        u64 where = ~0ull;
        int youngest = 4; // 0 its own batch, 1 this frame, 2 last frame, 3 older
        bool kind[4] = {};
        const auto check = [&](const State::CensusBatch& other, bool own) {
            kind[0] = kind[0] || CensusMeet(ring_program_writes, other.drawing_page_any) != ~0ull;
            kind[1] = kind[1] || CensusMeet(ring_reads, other.drawing_page_program_writes) != ~0ull;
            kind[2] = kind[2] || CensusMeet(ring_uploads, other.drawing_page_any) != ~0ull;
            kind[3] = kind[3] || CensusMeet(ring_reads, other.drawing_page_uploads) != ~0ull;
            // The ring writes what the drawing reads or writes, or reads what the drawing writes.
            u64 page = CensusMeet(ring_page_writes, other.drawing_page_any);
            if (page == ~0ull) {
                page = CensusMeet(ring_page_any, other.drawing_page_writes);
            }
            u64 chunk = CensusMeet(ring_chunk_writes, other.drawing_chunk_any);
            if (chunk == ~0ull) {
                chunk = CensusMeet(ring_chunk_any, other.drawing_chunk_writes);
            }
            if (page != ~0ull) {
                const int age = own ? 0 : other.frame == s.frame ? 1 : other.frame + 1 == s.frame ? 2 : 3;
                youngest = std::min(youngest, age);
            }
            by_page = by_page || page != ~0ull;
            by_chunk = by_chunk || chunk != ~0ull;
            where = where == ~0ull ? page : where;
            unknown = unknown || other.drawing_unknown;
        };
        for (const State::CensusBatch& other : s.census_flying) {
            check(other, false);
        }
        check(drawing, true);
        if (youngest < 4) {
            ++s.census_age[youngest];
        }
        for (int k = 0; k < 4; ++k) {
            s.census_kind[k] += kind[k] ? 1 : 0;
        }
        s.census_count[1] += by_page ? 1 : 0;
        s.census_count[2] += by_chunk ? 1 : 0;
        s.census_count[3] += unknown ? 1 : 0;
        s.census_count[4] += s.census_ring.overflow ? 1 : 0;
        if (by_page && where != ~0ull && s.census_samples.size() < 8) {
            char text[64];
            std::snprintf(text, sizeof(text), "%#llx", static_cast<unsigned long long>(s.memory_base + where));
            s.census_samples.push_back(text);
        }
    }
    // On the card from now on: the batch's whole drawing, before and after the ring's work.
    State::CensusPart whole = s.census_drawing;
    for (auto list : {&State::CensusPart::reads, &State::CensusPart::writes, &State::CensusPart::uploads}) {
        (whole.*list).insert((whole.*list).end(), (s.census_drawing_after.*list).begin(),
                             (s.census_drawing_after.*list).end());
    }
    whole.unknown = whole.unknown || s.census_drawing_after.unknown || s.census_drawing_after.overflow;
    drawing.drawing_unknown = whole.unknown || whole.overflow;
    round_both(whole, 4096, &drawing.drawing_page_any, &drawing.drawing_page_writes);
    round_both(whole, kSyncChunk, &drawing.drawing_chunk_any, &drawing.drawing_chunk_writes);
    drawing.drawing_page_program_writes = CensusRound(whole.writes, 4096);
    drawing.drawing_page_uploads = CensusRound(whole.uploads, 4096);
    if (!whole.reads.empty() || !whole.writes.empty() || !whole.uploads.empty()) {
        ++s.census_count[5];
        s.census_flying.push_back(std::move(drawing));
        if (s.census_flying.size() > 256) {
            s.census_flying.pop_front();
        }
    }
    s.census_ring = {};
    s.census_drawing = {};
    s.census_drawing_after = {};
}

void Touch(State& s, u64 start, u64 bytes, u8 sides = kSideBoth) {
    if (start >= s.memory_base && start < s.memory_base + s.memory_size) {
        CensusNote(s, false, start - s.memory_base, bytes); // gpu_queue_census: what this part reads
    }
    if (start < s.memory_base || start >= s.memory_base + s.memory_size || s.chunk_heat.empty()) {
        return;
    }
    const u64 first = (start - s.memory_base) / kSyncChunk;
    u64 last = (start - s.memory_base + bytes) / kSyncChunk;
    last = last < s.chunk_heat.size() ? last : s.chunk_heat.size() - 1;
    last = last - first > 1024 ? first + 1024 : last; // a size that makes no sense: its start will do
    // Hot parts too (gpu_ask_hot): they are looked at once, when a call of the game starts, and another
    // thread of the game may write them before a later batch of the same call. Tunnel combat, 19/11/2026:
    // particle data written that way reached the card late, and with narrower questions
    // (gpu_sync_gap=2) the card got stuck on it; the wide questions had only passed over it by chance.
    static const bool hot_too = Config::Get().gpu_ask_hot; // settings do not change while the game runs
    const bool real = (sides & kSideReal) != 0, other = (sides & kSideOther) != 0 && !s.chunk_audit.empty();
    for (u64 n = first; n <= last; ++n) {
        if (s.chunk_heat[n] != 0 && !hot_too) {
            continue;
        }
        if (real && s.chunk_asked[n] != s.sync_batch) {
            s.chunk_asked[n] = s.sync_batch; // once per batch
            s.asked_chunks.push_back(static_cast<u32>(n));
            if (!s.chunk_asked_frame.empty()) {
                s.chunk_asked_frame[n] = s.frame; // gpu_look_audit
            }
        }
        if (other && s.chunk_audit[n] != s.sync_batch) {
            s.chunk_audit[n] = s.sync_batch;
            s.audit_chunks.push_back(static_cast<u32>(n));
        }
    }
}

// The same for everything a program can reach from its 16 user-data registers: buffer
// descriptors held in the registers, and the tables of descriptors and pointers the registers
// point at (the vertex buffer table, the extended user data). Whatever looks like an address of
// the game's memory counts; too much is harmless.
void TouchFrom(State& s, const u32* data, u8 side = kSideReal) {
    if (s.memory == s.host_memory || s.chunk_heat.empty()) {
        return;
    }
    const u64 low = s.memory_base, high = s.memory_base + s.memory_size;
    // The same buffer or table comes with draw after draw: each is looked at once per batch.
    std::array<State::Touched, 8192>& memos = side == kSideOther ? s.touched_audit : s.touched;
    const auto seen = [&s, &memos](u64 base, u64 bytes) {
        State::Touched& memo = memos[((base >> 6) ^ (bytes * 0x9E3779B1ull)) % memos.size()];
        if (memo.base == base && memo.bytes == bytes && memo.batch == s.sync_batch) {
            return true;
        }
        memo = State::Touched{base, bytes, s.sync_batch};
        return false;
    };
    const auto descriptor = [&](const u32* w) {
        const u64 base = w[0] | (static_cast<u64>(w[1] & 0xFF) << 32);
        if (base < low || base >= high) {
            return;
        }
        const u32 stride = (w[1] >> 16) & 0x3FFF;
        u64 bytes = stride != 0 ? static_cast<u64>(stride) * w[2] : w[2];
        bytes = bytes > (256ull << 20) ? 0x10000 : bytes + 64; // not a size: a pointer; some room after it
        if (!seen(base, bytes)) {
            Touch(s, base, bytes, side);
        }
    };
    for (u32 i = 0; i + 3 < 16; ++i) {
        descriptor(data + i);
    }
    const u32 words = Config::Get().gpu_touch_table_words; // test option: 64 until 19/11/2026
    for (u32 i = 0; i + 1 < 16; ++i) {
        const u64 table = data[i] | (static_cast<u64>(data[i + 1] & 0xFFFF) << 32);
        if ((table & 3) != 0 || table < low || table + 4ull * words > high || seen(table, ~0ull)) {
            continue;
        }
        Touch(s, table, 4ull * words, side);
        const u32* w = reinterpret_cast<const u32*>(table);
        for (u32 n = 0; n + 3 < words; n += 2) {
            descriptor(w + n);
        }
    }
}

// The same from a program's analysis (gpu_touch_analysed): the words its loads read and the buffers
// it reads and writes through (Gcn::ReadPlaces), nothing else. A program that also reads places its
// analysis could not follow, or one not analysed, is guessed for from its user data (TouchFrom).
void TouchProgram(State& s, const Gcn::ProgramResources* resources, const u32* data, u8 side) {
    if (s.memory == s.host_memory || s.chunk_heat.empty()) {
        return;
    }
    ++s.touch_programs;
    if (resources == nullptr || !Gcn::ReadPlaces(*resources, data, &s.places)) {
        ++s.touch_guessed;
        TouchFrom(s, data, side);
        return;
    }
    std::array<State::Touched, 8192>& memos = side == kSideOther ? s.touched_audit : s.touched;
    for (const auto& [base, bytes] : s.places) {
        State::Touched& memo = memos[((base >> 6) ^ (bytes * 0x9E3779B1ull)) % memos.size()];
        if (memo.base == base && memo.bytes == bytes && memo.batch == s.sync_batch) {
            continue; // the same table or buffer, draw after draw: once per batch
        }
        memo = State::Touched{base, bytes, s.sync_batch};
        Touch(s, base, bytes, side);
    }
}

// gpu_touch_thread: what draws and dispatches read is worked out by a helper thread of its own
// (TouchProgram, Touch); the walker only leaves a note of what to look at and goes on. Every note
// left is worked out before the next look at the memory (SyncMemory waits for them) and before the
// pace line reads the counters: in between, asked_chunks, chunk_asked, the memos, `places` and the
// counters belong to the helper. The notes are read in the order they were left.
// The walker's and the helper's counts sit on cache lines of their own, and so does each note: a
// thread writes only its own line, and the walker keeps copies (left, done_seen), so leaving a note
// does not wait for a line the helper has just written (the "pace" profile showed ~0.45 ms a frame
// of such waits when they shared one).
constexpr u64 kAskNotes = 1ull << 14;
struct alignas(64) AskNote {
    bool program;                           // a program's reads (TouchProgram), else a range (Touch)
    const Gcn::ProgramResources* resources; // the program's analysis (nullptr: none, guessed)
    u64 start, bytes;                       // the range
    u32 data[16];                           // the program's user data as it was
};
struct Asker {
    std::vector<AskNote> notes = std::vector<AskNote>(kAskNotes);
    bool started = false;
    alignas(64) std::atomic<u64> written{0}; // notes left so far (the walker's count)
    alignas(64) std::atomic<u64> done{0};    // notes worked out (the helper's count)
    alignas(64) std::atomic<bool> asleep{false};
    alignas(64) u64 left = 0; // the walker's: notes left (what it stores in `written`)
    u64 done_seen = 0;        // the helper's count when the walker last read it
};

Asker& GetAsker() {
    static Asker asker;
    return asker;
}

bool AskOnHelper() {
    static const bool on = Config::Get().gpu_touch_thread && Config::Get().gpu_touch_analysed &&
                           !Config::Get().gpu_touch_audit;
    return on;
}

void AskerThread(State* s) {
    SetThreadDescription(GetCurrentThread(), L"memory asker");
    Asker& a = GetAsker();
    for (;;) {
        const u64 from = a.done.load(std::memory_order_relaxed);
        u64 until = a.written.load(std::memory_order_acquire);
        for (u32 spin = 0; until == from && spin < 4000; ++spin) { // notes come every microsecond or so
            _mm_pause();
            until = a.written.load(std::memory_order_acquire);
        }
        if (until == from) { // nothing for a while (between frames): sleep until a note comes
            a.asleep.store(true);
            if (a.written.load() == from) {
                a.written.wait(from);
            }
            a.asleep.store(false, std::memory_order_relaxed);
            continue;
        }
        for (u64 n = from; n < until; ++n) {
            const AskNote& note = a.notes[n & (kAskNotes - 1)];
            if (note.program) {
                TouchProgram(*s, note.resources, note.data, kSideReal);
            } else {
                Touch(*s, note.start, note.bytes);
            }
        }
        a.done.store(until, std::memory_order_release);
    }
}

// The next free note (waits while all are taken; the helper is woken if it sleeps).
AskNote& NextNote(State& s) {
    Asker& a = GetAsker();
    if (!a.started) {
        a.started = true;
        std::thread(AskerThread, &s).detach();
    }
    const u64 at = a.left;
    while (at - a.done_seen >= kAskNotes) { // the ring looks full: see how far the helper got
        a.done_seen = a.done.load(std::memory_order_acquire);
        if (at - a.done_seen < kAskNotes) {
            break;
        }
        if (a.asleep.load()) {
            a.written.notify_one();
        }
        _mm_pause();
    }
    return a.notes[at & (kAskNotes - 1)];
}

// The store of `written` and the load of `asleep` may pass each other (x86 lets a load go before an
// earlier store), as may the helper's store of `asleep` and its load of `written`: the helper can then
// fall asleep with a note left. Nothing hangs on it: WaitForAsker, DrainRecorder and the full-ring
// loops wake a sleeping helper while they wait. A fence here would cost every note (review of
// 21/11/2026); the same holds for CloseRecordSlot.
void LeaveNote() {
    Asker& a = GetAsker();
    a.written.store(++a.left, std::memory_order_release);
    if (a.asleep.load(std::memory_order_relaxed)) {
        a.written.notify_one();
    }
}

// Before anything reads or changes what the helper works on. A note left just as the helper fell
// asleep is not lost: it is woken here while notes are left.
void WaitForAsker() {
    if (!AskOnHelper()) {
        return;
    }
    Asker& a = GetAsker();
    const u64 until = a.written.load(std::memory_order_relaxed);
    while (a.done.load(std::memory_order_acquire) != until) {
        if (a.asleep.load()) {
            a.written.notify_one();
        }
        _mm_pause();
    }
}

// What programs about to run read, worked out here or by the helper (gpu_touch_thread).
void AskRange(State& s, u64 start, u64 bytes) {
    if (!AskOnHelper()) {
        Touch(s, start, bytes);
        return;
    }
    AskNote& note = NextNote(s);
    note.program = false;
    note.start = start;
    note.bytes = bytes;
    LeaveNote();
}

void AskProgram(State& s, const Gcn::ProgramResources* resources, const u32* data, u8 side) {
    if (!AskOnHelper()) {
        TouchProgram(s, resources, data, side);
        return;
    }
    if (s.memory == s.host_memory || s.chunk_heat.empty()) {
        return;
    }
    AskNote& note = NextNote(s);
    note.program = true;
    note.resources = resources;
    std::memcpy(note.data, data, sizeof(note.data));
    LeaveNote();
}

void FinishAll(State& s);
void TakeEarlyWholeLook(State& s, std::vector<VkBufferCopy>& regions, SyncLookPace* pace);

// Build the hot runs, joining hot chunks across gaps up to the configured limit.
void BuildHotRuns(State& s, SyncLookPace* pace) {
    s.hot_runs.clear();
    if (pace) {
        pace->hot_gap_pages = 0;
        pace->hot_gaps_known = true;
    }
    const u64 chunks = s.chunk_heat.size();
    for (u64 n = 0; n < chunks; ++n) {
        if (s.chunk_heat[n] == 0) {
            continue;
        }
        --s.chunk_heat[n];
        const u64 start = n * kSyncChunk;
        const u64 end = std::min(start + kSyncChunk, s.memory_size);
        if (!s.hot_runs.empty() && start - s.hot_runs.back().second <= SyncGap() * kSyncChunk) {
            if (pace) {
                pace->hot_gap_pages += (start - s.hot_runs.back().second) / 0x1000;
            }
            s.hot_runs.back().second = end;
        } else {
            s.hot_runs.push_back({start, end});
        }
    }
}

// What a batch's programs and the card's copies write in the game's memory reaches the game's
// pages without Windows noting it (the card writes them, when the batch has run: at the latest
// by the end of the next frame). For the texture cache's question "has anything reached these
// bytes since frame n" (Textures::Setup::quiet) those parts count as written two frames from now.
void StampWritten(State& s, const std::vector<VkBufferCopy>& flag_ranges, const std::vector<std::pair<u64, u64>>& copied) {
    if (s.chunk_written.empty()) {
        return;
    }
    const auto stamp = [&s](u64 start, u64 end) {
        if (end <= start || start >= s.memory_size) {
            return;
        }
        const u64 last = std::min<u64>((end - 1) / kSyncChunk, s.chunk_written.size() - 1);
        for (u64 n = start / kSyncChunk; n <= last; ++n) {
            s.chunk_written[n] = s.frame + 2;
        }
    };
    const u64 piece_bytes = 4ull * Gcn::kWrittenPieceWords;
    for (const VkBufferCopy& range : flag_ranges) {
        stamp(range.srcOffset / 4 * piece_bytes, (range.srcOffset + range.size) / 4 * piece_bytes);
    }
    for (const auto& [start, end] : copied) {
        stamp(start, end);
    }
}

// Removes from the copies (sorted, disjoint, srcOffset == dstOffset) the bytes of the ranges in
// `out` ([first, second) offsets of the card's copy), splitting a copy where a range falls inside.
void LeaveOut(std::vector<VkBufferCopy>& regions, const std::vector<std::pair<u64, u64>>& out) {
    std::vector<VkBufferCopy> kept;
    kept.reserve(regions.size() + out.size());
    std::vector<std::pair<u64, u64>> pieces, next;
    for (const VkBufferCopy& region : regions) {
        pieces.assign(1, {region.dstOffset, region.dstOffset + region.size});
        for (const auto& [from, to] : out) {
            next.clear();
            for (const auto& [start, end] : pieces) {
                if (to <= start || from >= end) {
                    next.push_back({start, end});
                    continue;
                }
                if (start < from) {
                    next.push_back({start, from});
                }
                if (to < end) {
                    next.push_back({to, end});
                }
            }
            pieces.swap(next);
        }
        for (const auto& [start, end] : pieces) {
            kept.push_back(VkBufferCopy{start, start, end - start});
        }
    }
    regions.swap(kept);
}

// gpu_track_census (the first step of docs/tracing-by-protection.md, "M2"): how often memory that
// tracking by page protection would have locked is written again. A 256 KiB part found written
// after kCensusLong (or kCensusShort) frames without a write would have been locked by then: one
// "wake" (a fault, an unlock and a lock again). Counted once per part and frame, before the part's
// last-written frame moves on.
constexpr u64 kCensusLong = 300, kCensusShort = 60;

void CensusWake(State& s, u64 chunk) {
    static const bool census = Config::Get().gpu_track_census; // settings do not change while the game runs
    if (!census || s.chunk_written[chunk] >= s.frame) {
        return; // already counted this frame, or stamped ahead by the card's writes (StampWritten)
    }
    const u64 quiet = s.frame - s.chunk_written[chunk];
    s.census_wakes[0] += quiet >= kCensusLong ? 1 : 0;
    s.census_wakes[1] += quiet >= kCensusShort ? 1 : 0;
}

// Brings the card's copy of the game's memory up to date: records into `into` the copies of the
// pages the game wrote since the last time; that batch of commands has to run before the one
// about to be sent. The pages' bytes are taken now, into a staging buffer the card copies from,
// so the game may write them again at once and nothing has to be waited for.
// Returns 0: nothing to copy; 1: copies from the staging buffer; 2: too much for the staging
// buffer, the copies read the game's own pages: they have to have run before the game goes on.
// gpu_stage_copy_helper: the bytes of the written pages go into the staging buffer on two threads
// when there are many (megabytes a look in busy scenes: the copy is as fast as the memory allows on
// one thread). The helper takes the second half of the regions and the walker waits for it; both
// only read the game's pages, as the one copy did.
struct StageCopier {
    std::atomic<u32> asked{0}, done{0};
    std::atomic<u32> signal{0}; // changes when a look with a sweep of the hot parts begins (its copy is
                                // likely big: the helper wakes and stays near) and when a copy is asked
    const VkBufferCopy* regions = nullptr;
    size_t count = 0;
    u8* stage = nullptr;
    u64 memory_base = 0;
    bool started = false;
};
StageCopier g_stage_copier;

void StageCopierRun() {
    StageCopier& c = g_stage_copier;
    u32 seen = 0;
    for (;;) {
        u32 signal = c.signal.load(std::memory_order_acquire);
        u32 asked = c.asked.load(std::memory_order_acquire);
        for (u32 spin = 0; asked == seen && spin < 20000; ++spin) { // about half a millisecond near at hand
            _mm_pause();
            asked = c.asked.load(std::memory_order_acquire);
        }
        if (asked == seen) {
            WaitOnAddress(&c.signal, &signal, sizeof(signal), INFINITE);
            continue;
        }
        seen = asked;
        for (size_t i = 0; i < c.count; ++i) {
            std::memcpy(c.stage + c.regions[i].srcOffset,
                        reinterpret_cast<const void*>(c.memory_base + c.regions[i].dstOffset), c.regions[i].size);
        }
        c.done.store(seen, std::memory_order_release);
    }
}

size_t EndAskedRun(const std::vector<u32>& chunks, size_t i) {
    size_t j = i + 1;
    while (j < chunks.size() && chunks[j] <= chunks[j - 1] + 1 + SyncGap()) {
        ++j;
    }
    return j;
}

using SyncRanges = std::vector<std::pair<u64, u64>>;

// must_look combines overlapping or nearby ranges. Both the real and the audit look use this rule.
size_t EndMustLookRun(const SyncRanges& ranges, size_t i, u64& end) {
    size_t j = i + 1;
    while (j < ranges.size() && ranges[j].first <= end + kSyncChunk) {
        end = std::max(end, ranges[j].second);
        ++j;
    }
    return j;
}

void MergeMustLookRuns(SyncRanges& ranges, u64 memory_size) {
    std::sort(ranges.begin(), ranges.end());
    size_t kept = 0;
    for (size_t i = 0; i < ranges.size();) {
        u64 end = ranges[i].second;
        const size_t next = EndMustLookRun(ranges, i, end);
        ranges[kept++] = {ranges[i].first & ~0xFFFull, std::min((end + 0xFFF) & ~0xFFFull, memory_size)};
        i = next;
    }
    ranges.resize(kept);
}

bool CoversPage(const SyncRanges& runs, u64 offset) {
    const auto after = std::upper_bound(runs.begin(), runs.end(), std::pair<u64, u64>{offset, ~0ull});
    return after != runs.begin() && offset < std::prev(after)->second;
}

// The flag ranges are appended in queue order. Completing their batches also completes the
// on-card copy back and its HOST barrier. The host copy-back path still needs all its flags.
u64 CompletedLateFlags(State& s, u32 mode) {
    if (mode == 0 || s.late_flags.empty() || s.timeline == VK_NULL_HANDLE ||
        s.copy_back_pipeline == VK_NULL_HANDLE) {
        return 0;
    }
    auto& entries = s.late_flag_look.entries;
    assert(entries.size() == s.late_flags.size());
    u64 reached = 0;
    if (Vk::vkGetSemaphoreCounterValue(s.g->device, s.timeline, &reached) != VK_SUCCESS) {
        ++s.late_flag_look.done.failed_counters;
        return 0;
    }
    if (mode == 1) {
        size_t drop = 0;
        while (drop < entries.size() && entries[drop].mark != 0 && entries[drop].mark <= reached) {
            assert(reached >= entries[drop].mark);
            ++drop;
        }
        if (drop != 0) {
            entries.erase(entries.begin(), entries.begin() + static_cast<std::ptrdiff_t>(drop));
            s.late_flags.erase(s.late_flags.begin(), s.late_flags.begin() + static_cast<std::ptrdiff_t>(drop));
            s.prev_late_flags -= std::min(s.prev_late_flags, drop); // ReleasePrevious still owns its remaining prefix
        }
    }
    return reached;
}

void PeekLateFlagRange(const State& s, u64 start, u64 end, u64 mark, const char* option, LateFlagLook::Audit& audit) {
    ++audit.eligible;
    size_t found = 0;
    // CountWrittenPages has 64 slots. Use aligned slices of at most 64 Windows pages.
    for (u64 at = start; at < end; at += kSyncChunk) {
        bool success = false;
        found += AddrSpace::CountWrittenPages(s.memory_base + at, std::min(end - at, kSyncChunk), &success);
        audit.failed_peeks += !success ? 1 : 0;
    }
    audit.found += found;
    if (found != 0) {
        LOG_INFO(kLog, "%s audit, frame %llu, %s call %llu, pass %u, mark %llu: %zu written pages in flag range "
                       "%#llx..%#llx",
                 option, s.frame, kSyncCallNames[s.sync_call],
                 s.sync_call != kOutsideCall ? s.sync_submission : s.submission, s.pass_number, mark,
                 found, s.memory_base + start, s.memory_base + end);
    }
}

u32 SyncMemory(State& s, VkCommandBuffer into, size_t copy_back_ranges = 0) {
    WaitForAsker(); // what the programs of this batch read is all noted (gpu_touch_thread)
    if (s.memory == s.host_memory || s.memory == VK_NULL_HANDLE) {
        return 0;
    }
    static const bool look_counts = Config::Get().gpu_times && Config::Get().gpu_look_counts;
    SyncLookPace* const pace = look_counts ? &s.sync_look_pace : nullptr;
    static const u32 ask_mode = Config::Get().gpu_ask_once;
    static const u32 done_mode = Config::Get().gpu_late_done;
    static const u32 memo_mode = Config::Get().gpu_late_memo;
    if (pace) {
        pace->BeginSync(s.memory_size);
        pace->late_ranges.clear();
        if (pace->late_frame != s.frame) {
            pace->late_frame = s.frame;
            pace->late_seen.clear();
        }
    }
    std::vector<VkBufferCopy>& regions = s.sync_regions;
    regions.clear();
    if (s.sync_pages.empty()) {
        s.sync_pages.resize(1u << 16);
    }
    LARGE_INTEGER asked;
    QueryPerformanceCounter(&asked);
    struct Timed {
        State& s;
        LARGE_INTEGER& from;
        ~Timed() {
            LARGE_INTEGER now, per_second;
            QueryPerformanceCounter(&now);
            QueryPerformanceFrequency(&per_second);
            s.frame_sync_ms += static_cast<double>(now.QuadPart - from.QuadPart) * 1000.0 /
                               static_cast<double>(per_second.QuadPart);
        }
    } timed{s, asked};
    const u64 late_reached = done_mode != 0 ? CompletedLateFlags(s, done_mode) : 0;
    const u64 submission = s.sync_call != kOutsideCall ? s.sync_submission : s.submission;
    const bool memo_late = memo_mode != 0 && s.copy_back_pipeline != VK_NULL_HANDLE;
    auto& done_audit = s.late_flag_look.done;
    auto& memo_audit = s.late_flag_look.memo;
    bool audit_done = done_mode == 2 && late_reached != 0;
    bool audit_memo = memo_mode == 2 && memo_late && s.sync_call != kOutsideCall;
    if (pace) {
        pace->total.with_late += !s.late_flags.empty() ? 1 : 0;
    }
    // Asking Windows about all of the memory takes milliseconds (it walks every page), and the
    // game makes dozens of batches a frame. So the memory is looked at whole once per frame, and
    // in between the hot parts are swept and the batch asks for the parts its programs point at
    // (Touch) as well as the mandatory ranges below. A page neither hot nor pointed at from a
    // program's registers (reached only through an address inside a buffer) that is written and
    // used inside the same frame can reach the card one frame late.
    // gpu_ask_once also allows a pointed-at page to arrive late if a worker writes it after the
    // last kept ask and the reading batch's repeat ask is cut.
    const auto look = [&](u64 start, u64 size, SyncLookKind kind, u32 sources = 0,
                          std::span<const u32> chunks = {}) {
        auto* const ask_split = pace && kind == kAskedLook ? &pace->total.asks[s.sync_call] : nullptr;
        const bool audit_ask = ask_mode == 2 && kind == kAskedLook;
        const bool audit_late_done = audit_done && kind >= kLateFlagsLook;
        const bool audit_late_memo = audit_memo && kind >= kLateFlagsLook;
        u64 missed_chunk = ~0ull;
        u64 missed_pages = 0;
        const auto log_miss = [&] {
            if (missed_pages != 0) {
                const bool explicit_ask = std::binary_search(chunks.begin(), chunks.end(), missed_chunk);
                const char* part = explicit_ask ? "asked" : "gap";
                if (explicit_ask && pace) {
                    part = s.ask_once.history[missed_chunk].kind >= kAskHistoryCount ? "hot ask" : "quiet ask";
                }
                LOG_INFO(kLog, "gpu_ask_once audit, frame %llu, %s call %llu, pass %u: %llu written pages "
                               "at chunk %#llx (%s)",
                         s.frame, kSyncCallNames[s.sync_call], submission, s.pass_number, missed_pages,
                         s.memory_base + missed_chunk * kSyncChunk, part);
            }
        };
        if (ask_split) {
            for (const u32 chunk : chunks) {
                auto& split = (*ask_split)[s.ask_once.history[chunk].kind];
                ++split.ranges;
                split.spanned += (std::min((chunk + 1ull) * kSyncChunk, s.memory_size) - chunk * kSyncChunk + 0xFFF) /
                                 0x1000;
            }
            (*ask_split)[kAskGap].spanned +=
                (chunks.back() - chunks.front() + 1 - chunks.size()) * (kSyncChunk / 0x1000);
        }
        u32 owner = 0;
        SyncLookPace::Look counts;
        ++s.pace_looks;
        s.pace_looked_pages += (size + 0xFFF) / 0x1000;
        if (pace) {
            owner = pace->BeginLook();
            counts.spanned = (size + 0xFFF) / 0x1000;
        }
        for (;;) {
            LARGE_INTEGER before;
            if (pace) {
                QueryPerformanceCounter(&before);
            }
            const bool cut_ask = ask_mode == 1 && kind == kAskedLook;
            const bool cut_late_memo = memo_late && memo_mode == 1 && kind >= kLateFlagsLook;
            const bool check_take = audit_ask || audit_late_done || audit_late_memo || cut_ask || cut_late_memo;
            bool taken = false;
            const size_t count = AddrSpace::TakeWrittenPages(start, size, s.sync_pages.data(), s.sync_pages.size(),
                                                            check_take ? &taken : nullptr);
            LARGE_INTEGER after;
            if (pace) {
                QueryPerformanceCounter(&after);
                counts.ticks += static_cast<u64>(after.QuadPart - before.QuadPart);
            }
            if (check_take && !taken) {
                s.ask_once.failed_takes += audit_ask ? 1 : 0;
                done_audit.failed_takes += audit_late_done ? 1 : 0;
                memo_audit.failed_takes += audit_late_memo ? 1 : 0;
                if (cut_ask) {
                    for (const u32 chunk : chunks) {
                        s.ask_once.history[chunk].kept_frame = 0; // a later ask can retry
                    }
                }
                if (cut_late_memo) {
                    for (auto& entry : s.late_flag_look.entries) {
                        entry.submission = ~0ull;
                    }
                }
            }
            if (pace) {
                counts.found += count;
                for (size_t i = 0; i < count; ++i) {
                    const u64 offset = s.sync_pages[i] - s.memory_base;
                    pace->FoundPage(offset, owner);
                    if (ask_split) {
                        const u64 chunk = offset / kSyncChunk;
                        const u8 split = std::binary_search(chunks.begin(), chunks.end(), chunk)
                                             ? s.ask_once.history[chunk].kind : kAskGap;
                        ++(*ask_split)[split].found;
                    }
                    if ((sources & (1u << kLateFlagsLook)) != 0) {
                        for (const auto& range : pace->late_ranges) {
                            if (offset >= range.start && offset < range.end) {
                                ++pace->total.late[range.repeat].found;
                            }
                        }
                    }
                }
            }
            if (audit_ask) {
                const auto& kept = s.ask_once.kept_runs;
                for (size_t i = 0; i < count; ++i) {
                    const u64 offset = s.sync_pages[i] - s.memory_base;
                    if (!CoversPage(kept, offset)) {
                        const u64 chunk = offset / kSyncChunk;
                        if (chunk != missed_chunk) {
                            log_miss();
                            missed_chunk = chunk;
                            missed_pages = 0;
                        }
                        ++missed_pages;
                        ++s.ask_once.found;
                    }
                }
            }
            if (audit_late_done || audit_late_memo) {
                const auto check_coverage = [&](LateFlagLook::Audit& audit, const char* option, u64 offset) {
                    if (!CoversPage(audit.kept_runs, offset)) {
                        ++audit.omitted_found;
                        LOG_INFO(kLog, "%s audit, frame %llu, %s call %llu, pass %u: written page %#llx "
                                       "only covered by the original mandatory questions",
                                 option, s.frame, kSyncCallNames[s.sync_call], submission, s.pass_number,
                                 s.memory_base + offset);
                    }
                };
                for (size_t i = 0; i < count; ++i) {
                    const u64 offset = s.sync_pages[i] - s.memory_base;
                    if (audit_late_done) {
                        check_coverage(done_audit, "gpu_late_done", offset);
                    }
                    if (audit_late_memo) {
                        check_coverage(memo_audit, "gpu_late_memo", offset);
                    }
                }
            }
            for (size_t i = 0; i < count; ++i) {
                const u64 offset = s.sync_pages[i] - s.memory_base;
                CensusWake(s, offset / kSyncChunk);
                s.chunk_heat[offset / kSyncChunk] = SyncHeat();
                s.chunk_written[offset / kSyncChunk] = s.frame;
                if (!regions.empty() && regions.back().srcOffset + regions.back().size == offset) {
                    regions.back().size += 0x1000; // the page after the last one: one longer copy
                } else {
                    regions.push_back(VkBufferCopy{offset, offset, 0x1000});
                }
            }
            s.frame_synced_pages += static_cast<u32>(count);
            if (count < s.sync_pages.size()) {
                break;
            }
        }
        if (audit_ask) {
            log_miss();
            ++s.ask_once.baseline_questions;
            s.ask_once.omitted_pages += (size + 0xFFF) / 0x1000;
        }
        if (pace) {
            SyncLookPace::Look& totals = pace->total.looks[kind];
            ++totals.questions;
            totals.spanned += counts.spanned;
            totals.found += counts.found;
            totals.ticks += counts.ticks;
            if (kind == kMixedLook && (sources & (1u << kLateFlagsLook)) != 0) {
                ++pace->total.mixed_with_late;
                pace->total.mixed_with_late_pages += counts.spanned;
            }
        }
    };
    LARGE_INTEGER lap_from = asked;
    const auto lap = [&](u32 n) { // gpu_times: the time since the last call goes to part n
        LARGE_INTEGER now, per_second;
        QueryPerformanceCounter(&now);
        QueryPerformanceFrequency(&per_second);
        s.pace_sync_part_ms[n] += static_cast<double>(now.QuadPart - lap_from.QuadPart) * 1000.0 /
                                  static_cast<double>(per_second.QuadPart);
        lap_from = now;
    };
    // A piece of a submission whose pages were already looked at: only the parts its programs
    // point at that nothing earlier in the submission did are asked about, and the memo of what
    // was asked (chunk_asked, touched) carries on.
    TakeEarlyWholeLook(s, regions, pace); // what the look at the last frame's end found
    lap(0);
    // gpu_sync_whole_always (a test): every page the game wrote, before every batch; and an audit
    // of the pages the usual looks of this batch would not have found (they reach the card a frame
    // late). The usual looks: the whole memory once a frame, the hot parts once per call of the
    // game's, the parts the batch's programs point at, the buffers that must be looked at, and the
    // command stream's own writes.
    const bool audit = Config::Get().gpu_sync_whole_always;
    const bool usually_whole = s.sync_whole_due;
    std::vector<std::pair<u64, u64>> usual;
    if (audit && !usually_whole) {
        if (s.hot_looked != s.submission) {
            usual.insert(usual.end(), s.hot_runs.begin(), s.hot_runs.end());
        }
        for (const u64 chunk : s.asked_chunks) {
            usual.push_back({chunk * kSyncChunk, (chunk + 1) * kSyncChunk});
        }
        for (const auto& [start, end] : s.must_look) {
            usual.push_back({start & ~0xFFFull, end});
        }
        const u64 piece_bytes = 4ull * Gcn::kWrittenPieceWords;
        for (const VkBufferCopy& range : s.late_flags) {
            usual.push_back({range.srcOffset / 4 * piece_bytes, (range.srcOffset + range.size) / 4 * piece_bytes});
        }
        usual.insert(usual.end(), s.noted.begin(), s.noted.end());
        std::sort(usual.begin(), usual.end());
        size_t kept = 0; // merged into disjoint ranges, for the search below
        for (size_t i = 0; i < usual.size(); ++i) {
            if (kept != 0 && usual[i].first <= usual[kept - 1].second) {
                usual[kept - 1].second = std::max(usual[kept - 1].second, usual[i].second);
            } else {
                usual[kept++] = usual[i];
            }
        }
        usual.resize(kept);
    }
    if (audit) {
        s.sync_whole_due = true;
    }
    const size_t found_before = regions.size();
    const bool same = !s.sync_whole_due && s.hot_looked == s.submission;
    if (s.sync_whole_due) {
        s.sync_whole_due = false;
        s.hot_looked = s.submission;
        look(s.memory_base, s.memory_size, kWholeLook); // Windows answers the questions one at a time anyway
        lap(0);
        if (audit && !usually_whole) {
            ++s.audit_batches;
            for (size_t r = found_before; r < regions.size(); ++r) {
                for (u64 page = regions[r].dstOffset; page < regions[r].dstOffset + regions[r].size; page += 0x1000) {
                    const auto after = std::upper_bound(usual.begin(), usual.end(), std::make_pair(page, ~0ull));
                    const bool covered = after != usual.begin() && page < std::prev(after)->second;
                    if (!covered) {
                        ++s.audit_missed[page / kSyncChunk];
                        ++s.audit_missed_pages;
                    }
                }
            }
            if (s.frame >= s.audit_logged_frame + 300) { // about every 5 s: the chunks missed most
                s.audit_logged_frame = s.frame;
                std::vector<std::pair<u32, u64>> worst;
                for (const auto& [chunk, count] : s.audit_missed) {
                    worst.push_back({count, chunk});
                }
                std::sort(worst.rbegin(), worst.rend());
                std::string list;
                for (size_t i = 0; i < worst.size() && i < 12; ++i) {
                    char part[64];
                    std::snprintf(part, sizeof(part), "%s%#llx: %u", i == 0 ? "" : ", ",
                                  s.memory_base + worst[i].second * kSyncChunk, worst[i].first);
                    list += part;
                }
                LOG_INFO(kLog, "sync audit, frame %llu: in %llu batches the usual looks would have missed %llu written "
                               "pages, in %zu chunks of 256 KiB; most missed (chunk: pages): %s",
                         s.frame, s.audit_batches, s.audit_missed_pages, s.audit_missed.size(), list.c_str());
                s.audit_missed.clear();
                s.audit_batches = s.audit_missed_pages = 0;
            }
        }
        BuildHotRuns(s, pace);
    } else {
        // gpu_sync_gap_audit (a test, with a gpu_sync_gap under 16): pages written in the gaps that
        // a gap of 16 would have spanned and this one does not, asked without taking them (they stay
        // to be found as usual): what only the wide questions find.
        const auto audit_gap = [&](u64 from, u64 to, const char* between) {
            if (!Config::Get().gpu_sync_gap_audit || to <= from || to - from > 16 * kSyncChunk ||
                s.gap_audit_lines >= 400) {
                return;
            }
            const size_t count = AddrSpace::CountWrittenPages(s.memory_base + from, to - from);
            if (count != 0) {
                ++s.gap_audit_lines;
                LOG_INFO(kLog, "gap audit, frame %llu, pass %u: %zu page(s) written in %#llx..%#llx, a gap between %s "
                               "parts that only a wider question spans",
                         s.frame, s.pass_number, count, s.memory_base + from, s.memory_base + to, between);
            }
        };
        if (!same) {
            if (g_stage_copier.started) { // the copy after this sweep is likely big: the helper comes near
                g_stage_copier.signal.fetch_add(1, std::memory_order_release);
                WakeByAddressSingle(&g_stage_copier.signal);
            }
            if (pace) {
                ++pace->total.hot_sweeps;
                if (pace->hot_gaps_known) {
                    pace->total.hot_gap_pages += pace->hot_gap_pages;
                }
            }
            for (size_t r = 0; r < s.hot_runs.size(); ++r) {
                const auto& [start, end] = s.hot_runs[r];
                if (pace && !pace->hot_gaps_known) {
                    pace->total.hot_unknown_pages += (end - start + 0xFFF) / 0x1000;
                }
                look(s.memory_base + start, end - start, kHotLook);
                if (r + 1 < s.hot_runs.size()) {
                    audit_gap(end, s.hot_runs[r + 1].first, "hot");
                }
            }
            s.hot_looked = s.submission;
        }
        lap(1);
        // The parts the programs of this batch point at, neighbours in one question.
        std::sort(s.asked_chunks.begin(), s.asked_chunks.end());
        if (pace || ask_mode != 0) {
            auto& asks = s.ask_once;
            asks.history.resize(s.chunk_heat.size());
            asks.kept.clear();
            if (!same) {
                ++asks.sweep;
            }
            for (const u32 chunk : s.asked_chunks) {
                auto& stamp = asks.history[chunk];
                const bool hot = s.chunk_heat[chunk] != 0;
                if (pace) {
                    const AskHistory repeat = stamp.submission == submission ? kSameCallAsk : kLaterCallAsk;
                    const AskHistory history = stamp.frame != s.frame ? kFirstAsk : repeat;
                    stamp.kind = static_cast<u8>((hot ? kAskHistoryCount : 0) + history);
                    stamp.frame = s.frame;
                    stamp.submission = submission;
                }
                if (ask_mode != 0) {
                    // Heat records past discoveries. Workers can write after any look, including
                    // the hot sweep. Keep the first explicit hot ask after each sweep.
                    const bool hot_due = hot && (s.sync_call == kOutsideCall || stamp.kept_sweep != asks.sweep ||
                                                 stamp.kept_submission != submission);
                    if (stamp.kept_frame != s.frame || hot_due) {
                        asks.kept.push_back(chunk);
                        stamp.kept_frame = s.frame;
                        stamp.kept_sweep = hot ? asks.sweep : 0;
                        stamp.kept_submission = submission;
                    }
                }
            }
            if (ask_mode == 2) {
                asks.kept_runs.clear();
                for (size_t i = 0; i < asks.kept.size();) {
                    const size_t j = EndAskedRun(asks.kept, i);
                    const u64 start = asks.kept[i] * kSyncChunk;
                    const u64 end = std::min((asks.kept[j - 1] + 1) * kSyncChunk, s.memory_size);
                    asks.kept_runs.emplace_back(start, end);
                    i = j;
                }
                asks.kept_questions += asks.kept_runs.size();
            }
        }
        const auto& asked_chunks = ask_mode == 1 ? s.ask_once.kept : s.asked_chunks;
        for (size_t i = 0; i < asked_chunks.size();) {
            const size_t j = EndAskedRun(asked_chunks, i);
            const u64 start = asked_chunks[i] * kSyncChunk;
            const u64 end = (asked_chunks[j - 1] + 1) * kSyncChunk;
            // gpu_track_census: whether every part of this question had been quiet kCensusLong frames
            // (tracking by protection would not ask: those parts would be locked), and what it cost.
            const bool census = Config::Get().gpu_track_census;
            u32 kind = 0;
            LARGE_INTEGER before{};
            if (census) {
                for (u64 c = start / kSyncChunk; c < end / kSyncChunk && c < s.chunk_written.size(); ++c) {
                    const bool quiet = s.chunk_written[c] < s.frame && s.frame - s.chunk_written[c] >= kCensusLong;
                    s.census_asked_parts[quiet ? 0 : 1] += 1;
                    kind |= quiet ? 0 : 1;
                }
                QueryPerformanceCounter(&before);
            }
            if (pace) {
                const u64 gap_chunks = asked_chunks[j - 1] - asked_chunks[i] + 1 - (j - i);
                pace->total.asked_gap_pages += gap_chunks * (kSyncChunk / 0x1000);
            }
            look(s.memory_base + start, std::min(end, s.memory_size) - start, kAskedLook, 0,
                 std::span<const u32>(asked_chunks).subspan(i, j - i));
            if (census) {
                LARGE_INTEGER after, per_second;
                QueryPerformanceCounter(&after);
                QueryPerformanceFrequency(&per_second);
                s.census_asked_ms[kind] += static_cast<double>(after.QuadPart - before.QuadPart) * 1000.0 /
                                           static_cast<double>(per_second.QuadPart);
                s.census_asked_questions[kind] += 1;
            }
            if (j < asked_chunks.size()) {
                audit_gap(end, asked_chunks[j] * kSyncChunk, "asked");
            }
            i = j;
        }
        if (ask_mode == 2) {
            for (const auto& [start, end] : s.ask_once.kept_runs) {
                s.ask_once.omitted_pages -= (end - start + 0xFFF) / 0x1000;
            }
        }
        lap(2);
    }
    // And the pieces batches sent ahead wrote that are not back in the game's pages yet: what
    // another thread wrote there since is caught now (then the copy back waits, see below), not
    // found only when the copy back has already gone over it.
    const size_t late_start = s.must_look.size();
    if (audit_done) {
        done_audit.kept_runs = s.must_look;
    }
    if (audit_memo) {
        memo_audit.kept_runs = s.must_look;
    }
    for (size_t i = 0; i < s.late_flags.size(); ++i) {
        const VkBufferCopy& range = s.late_flags[i];
        const u64 piece_bytes = 4ull * Gcn::kWrittenPieceWords;
        const u64 start = range.srcOffset / 4 * piece_bytes;
        const u64 end = (range.srcOffset + range.size) / 4 * piece_bytes;
        const u64 page_start = start & ~0xFFFull;
        const u64 page_end = std::min((end + 0xFFF) & ~0xFFFull, s.memory_size);
        bool skip_done = false, skip_memo = false;
        if (memo_late || audit_done) {
            auto& entry = s.late_flag_look.entries[i];
            const bool repeat = s.sync_call != kOutsideCall && entry.submission == submission;
            if (memo_late) {
                entry.submission = s.sync_call != kOutsideCall ? submission : ~0ull;
                if (repeat && memo_mode == 1) {
                    continue; // keep the entry for the overlap wait and eventual release
                }
                skip_memo = repeat && audit_memo;
                if (skip_memo) {
                    PeekLateFlagRange(s, page_start, page_end, entry.mark, "gpu_late_memo", memo_audit);
                }
            }
            skip_done = audit_done && entry.mark != 0 && entry.mark <= late_reached;
            if (skip_done) {
                assert(late_reached >= entry.mark);
                PeekLateFlagRange(s, page_start, page_end, entry.mark, "gpu_late_done", done_audit);
            }
        }
        if (audit_done && !skip_done) {
            done_audit.kept_runs.emplace_back(start, end);
        }
        if (audit_memo && !skip_memo) {
            memo_audit.kept_runs.emplace_back(start, end);
        }
        s.must_look.emplace_back(start, end);
        if (pace) {
            auto [pos, first] = pace->late_seen.try_emplace({start, end}, 0);
            if (pos->second != pace->total.syncs) { // duplicate entries share this SyncMemory question
                pos->second = pace->total.syncs;
                pace->late_ranges.push_back({page_start, page_end, !first});
                auto& split = pace->total.late[!first];
                ++split.ranges;
                split.spanned += (page_end - page_start + 0xFFF) / 0x1000;
            }
        }
    }
    audit_done = audit_done && done_audit.kept_runs.size() < s.must_look.size();
    audit_memo = audit_memo && memo_audit.kept_runs.size() < s.must_look.size();
    if (audit_done) {
        MergeMustLookRuns(done_audit.kept_runs, s.memory_size);
    }
    if (audit_memo) {
        MergeMustLookRuns(memo_audit.kept_runs, s.memory_size);
    }
    if (pace) {
        // Texture entries come first, then Flush appends copy_back, and the loop above adds late_flags.
        // Preserve the provenance beside the original sorted ranges without changing the merge.
        auto& sources = pace->must_look_sources;
        sources.clear();
        for (size_t i = 0; i < s.must_look.size(); ++i) {
            const SyncLookKind kind = i >= late_start ? kLateFlagsLook :
                                      i >= late_start - copy_back_ranges ? kCopyBackLook : kTextureLook;
            sources.emplace_back(s.must_look[i], 1u << kind);
        }
        std::sort(sources.begin(), sources.end());
    }
    std::sort(s.must_look.begin(), s.must_look.end());
    for (size_t i = 0; i < s.must_look.size();) { // overlapping buffers: one question
        const u64 from = s.must_look[i].first & ~0xFFFull;
        u64 to = s.must_look[i].second;
        const size_t j = EndMustLookRun(s.must_look, i, to);
        to = (to + 0xFFF) & ~0xFFFull;
        u32 sources = 0;
        SyncLookKind kind = kMixedLook;
        if (pace) {
            for (size_t n = i; n < j; ++n) {
                sources |= pace->must_look_sources[n].second;
            }
            if (std::has_single_bit(sources)) {
                kind = static_cast<SyncLookKind>(std::countr_zero(sources));
            }
        }
        look(s.memory_base + from, std::min(to, s.memory_size) - from, kind, sources);
        i = j;
    }
    s.must_look.clear();
    if (!s.chunk_audit.empty()) { // gpu_touch_audit: what only one way asked about
        for (const u32 n : s.asked_chunks) {
            ++(s.chunk_audit[n] == s.sync_batch ? s.audit_both : s.audit_only_real);
        }
        for (const u32 n : s.audit_chunks) {
            s.audit_only_other += s.chunk_asked[n] != s.sync_batch ? 1 : 0;
        }
        s.audit_chunks.clear();
    }
    s.asked_chunks.clear();
    if (!same) {
        ++s.sync_batch;
    }
    for (const auto& [start, end] : s.noted) { // the command stream's own writes, with what the looks found
        regions.push_back(VkBufferCopy{start, start, end - start});
    }
    s.noted.clear();
    // Each page once. A page can also come twice from the looks: found by the look at the whole
    // memory made at the last frame's end, and written again (and found again) since. A copy
    // command may not write the same bytes from two regions (Vulkan's validation caught it in
    // combat after 19/11/2026, when that look began to run beside the game).
    if (regions.size() > 1) {
        std::sort(regions.begin(), regions.end(),
                  [](const VkBufferCopy& a, const VkBufferCopy& b) { return a.dstOffset < b.dstOffset; });
        size_t last = 0;
        for (size_t i = 1; i < regions.size(); ++i) {
            VkBufferCopy& kept = regions[last];
            if (regions[i].dstOffset <= kept.dstOffset + kept.size) {
                const u64 end = regions[i].dstOffset + regions[i].size;
                kept.size = end > kept.dstOffset + kept.size ? end - kept.dstOffset : kept.size;
            } else {
                regions[++last] = regions[i];
            }
        }
        regions.resize(last + 1);
        for (VkBufferCopy& region : regions) {
            region.srcOffset = region.dstOffset;
        }
    }
    if (regions.empty()) {
        return 0;
    }
    if (Config::Get().gpu_scan_programs && !s.packs_ready && Config::Get().gpu_shader_cache &&
        !Config::Get().shader_dump) {
        QueueScan(s, regions); // compute programs the game has just loaded: made before their first use
    }
    if (!s.late_flags.empty()) {
        // A page the game wrote lies in a buffer that a batch sent ahead writes too: what that
        // batch wrote has to be back in the game's pages before the page is taken, or the old
        // bytes of the page would go over the new ones in the card's copy.
        const u64 piece_bytes = 4ull * Gcn::kWrittenPieceWords;
        bool meets = false;
        for (size_t i = 0; i < s.late_flags.size() && !meets; ++i) {
            const u64 start = s.late_flags[i].srcOffset / 4 * piece_bytes;
            const u64 end = (s.late_flags[i].srcOffset + s.late_flags[i].size) / 4 * piece_bytes;
            for (const VkBufferCopy& region : regions) {
                if (region.dstOffset < end && region.dstOffset + region.size > start) {
                    meets = true;
                    break;
                }
            }
        }
        if (meets) {
            ++s.frame_late_met;
            ++s.pace_late_met;
            WaitSite site(s, 8);
            FinishAll(s);
        }
    }
    if (!s.late_copied.empty()) {
        // The same for the copies the card makes for the command stream (CardCopy): the game's own
        // page gets the copied bytes only when the batch has run.
        bool meets = false;
        for (size_t i = 0; i < s.late_copied.size() && !meets; ++i) {
            for (const VkBufferCopy& region : regions) {
                if (region.dstOffset < s.late_copied[i].second &&
                    region.dstOffset + region.size > s.late_copied[i].first) {
                    meets = true;
                    break;
                }
            }
        }
        if (meets && Config::Get().gpu_card_fills) {
            // Those bytes are left out instead of waiting for that batch: the card writes them
            // itself, in its copy and in the game's page, in order; the rest of the page goes now.
            // The end is the same as after the wait (the card's bytes over whatever was there).
            // Waiting cost 1.3 ms a frame in tunnel combat once small fills went to the card.
            LeaveOut(regions, s.late_copied);
        } else if (meets) {
            ++s.frame_late_met;
            ++s.pace_late_met;
            WaitSite site(s, 8);
            FinishAll(s);
        }
    }
    if (regions.empty()) {
        return 0; // all of it left out
    }
    u64 total = 0;
    for (const VkBufferCopy& region : regions) {
        total += region.size;
    }
    const bool staged = s.stage != VK_NULL_HANDLE && total <= kStageBytes / 2;
    if (staged) {
        if (s.stage_used + total > StageLimit(s)) {
            ++s.pace_stage_waits;
            WaitSite site(s, 8);
            FinishAll(s); // the card has to be done with what is staged before it is written over
        }
        for (VkBufferCopy& region : regions) {
            region.srcOffset = s.stage_used;
            s.stage_used += region.size;
        }
        static const u64 helper_from = static_cast<u64>(Config::Get().gpu_stage_copy_helper) << 10; // KiB; 0: off
        size_t mine = regions.size();
        if (helper_from != 0 && total >= helper_from && regions.size() > 1) {
            u64 bytes = 0;
            mine = 0;
            while (mine + 1 < regions.size() && bytes + regions[mine].size <= total / 2) {
                bytes += regions[mine++].size;
            }
            mine = mine == 0 ? 1 : mine;
            StageCopier& c = g_stage_copier;
            if (!c.started) {
                c.started = true;
                std::thread(StageCopierRun).detach();
            }
            c.regions = regions.data() + mine;
            c.count = regions.size() - mine;
            c.stage = s.stage_data;
            c.memory_base = s.memory_base;
            c.asked.fetch_add(1, std::memory_order_release);
            c.signal.fetch_add(1, std::memory_order_release);
            WakeByAddressSingle(&c.signal);
            ++s.pace_stage_helped;
        }
        for (size_t i = 0; i < mine; ++i) {
            std::memcpy(s.stage_data + regions[i].srcOffset,
                        reinterpret_cast<const void*>(s.memory_base + regions[i].dstOffset), regions[i].size);
        }
        if (mine != regions.size()) {
            StageCopier& c = g_stage_copier;
            const u32 asked = c.asked.load(std::memory_order_relaxed);
            while (c.done.load(std::memory_order_acquire) != asked) {
                _mm_pause();
            }
        }
        if (pace) {
            pace->Staged(regions, total, s.frame);
        }
    }
    VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    Vk::vkResetCommandBuffer(into, 0);
    Vk::vkBeginCommandBuffer(into, &begin);
    // Batches sent ahead may still be reading or writing these pages (and an earlier batch's
    // copies writing them): the new bytes land only after them. Without this the card may run
    // the copy early, and a draw of an earlier batch reads the bytes of a later one.
    VkMemoryBarrier before{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    before.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
    before.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    Vk::vkCmdPipelineBarrier(into, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &before,
                             0, nullptr, 0, nullptr);
    if (s.census) { // gpu_queue_census: this batch's uploads, given to the part that reads those bytes
        const std::vector<State::CensusRange> ring_reads = CensusRound(s.census_ring.reads, 4096);
        for (const VkBufferCopy& region : regions) {
            const std::vector<State::CensusRange> one{{region.dstOffset, region.dstOffset + region.size}};
            const bool ring = CensusMeet(one, ring_reads) != ~0ull;
            State::CensusPart& part = ring ? s.census_ring : s.census_drawing;
            if (part.uploads.size() < 4096) {
                part.uploads.push_back(one[0]);
            } else {
                part.overflow = true;
            }
        }
    }
    if (s.sparse) { // gpu_mirror_sparse: memory written for the first time gets card memory first
        for (const VkBufferCopy& region : regions) {
            MakeResident(s, region.dstOffset, region.size, true, "the game's writes");
        }
    }
    Vk::vkCmdCopyBuffer(into, staged ? s.stage : s.host_memory, s.memory, static_cast<u32>(regions.size()),
                        regions.data());
    // And everything after it on the queue reads the new bytes, however it reads them: programs,
    // index and vertex fetches, the arguments of indirect draws and dispatches, copies.
    VkMemoryBarrier after{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    after.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    after.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_UNIFORM_READ_BIT |
                          VK_ACCESS_INDIRECT_COMMAND_READ_BIT | VK_ACCESS_INDEX_READ_BIT |
                          VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT |
                          VK_ACCESS_TRANSFER_WRITE_BIT;
    Vk::vkCmdPipelineBarrier(into, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1, &after,
                             0, nullptr, 0, nullptr);
    Vk::vkEndCommandBuffer(into);
    return staged ? 1 : 2;
}

void EndScope(State& s) {
    if (s.in_scope) {
        Vk::vkCmdEndRendering(Direct(s));
        s.in_scope = false;
    }
}

// gpu_times: reads the card's clock at this point of the batch being recorded, for work of the
// given kind in the current pass. Nothing happens while the pass and kind are those of the last
// reading (`force` reads anyway: the end of a batch).
// The barrier that makes what dispatches wrote into the game's memory (the card's copy) seen by
// whatever comes after it on the queue. Outside a scope.
void ComputeBarrier(State& s) {
    if (!s.compute_wrote || !s.recording) {
        return;
    }
    EndScope(s);
    VkMemoryBarrier barrier{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    barrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
    barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_UNIFORM_READ_BIT |
                            VK_ACCESS_INDIRECT_COMMAND_READ_BIT | VK_ACCESS_INDEX_READ_BIT |
                            VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT;
    Vk::vkCmdPipelineBarrier(Direct(s), VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0,
                             1, &barrier, 0, nullptr, 0, nullptr);
    s.compute_wrote = false;
    s.sync_asked = false;
    ++s.frame_compute_barriers;
}

void MarkTime(State& s, bool compute, bool force = false, u64 program = 0) {
    if (s.time_pool == VK_NULL_HANDLE || !s.recording) {
        return;
    }
    if (s.time_marks.size() >= kTimeMarks) {
        ++s.time_marks_dropped; // said in the rings' line: the card times are then too low
        return;
    }
    if (!force && !s.time_marks.empty() && s.time_marks.back().pass == s.pass_number &&
        s.time_marks.back().compute == compute && s.time_marks.back().program == 0 &&
        s.time_marks.back().ring == s.in_ring) {
        return;
    }
    EndScope(s); // the clock is read between draws, not inside a scope: the card works tile by tile there
    Vk::vkCmdWriteTimestamp(Direct(s), VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, s.time_pool,
                            static_cast<u32>(s.time_marks.size()));
    s.time_marks.push_back({s.pass_number, compute, program, s.in_ring});
}

// gpu_times: the readings of a batch that has run, added to the frame's sums.
void TakeTimes(State& s, VkQueryPool pool, const std::vector<State::TimeMark>& marks) {
    if (pool == VK_NULL_HANDLE || marks.size() < 2) {
        return;
    }
    std::vector<u64> ticks(marks.size());
    if (Vk::vkGetQueryPoolResults(s.g->device, pool, 0, static_cast<u32>(ticks.size()), 8 * ticks.size(),
                                  ticks.data(), 8, VK_QUERY_RESULT_64_BIT) != VK_SUCCESS) {
        return;
    }
    for (size_t i = 0; i + 1 < ticks.size(); ++i) {
        const double ms = static_cast<double>(ticks[i + 1] - ticks[i]) * s.g->timestamp_period / 1.0e6;
        s.pass_time[{marks[i].pass, marks[i].compute}] += ms;
        s.frame_card_ms += ms;
        if (marks[i].ring) {
            s.ring_ms += ms;
        }
        if (marks[i].program != 0) {
            auto& [program_ms, count] = s.program_time[marks[i].program];
            program_ms += ms;
            ++count;
        }
    }
}

// What compute programs wrote into the card's copy of the game's memory goes back to the game's
// pages: the pieces they flagged, in the parts of the flags buffer noted in State::late_flags
// (the flags were read back with the batches). Everything sent has to have run.
void CopyBack(State& s) {
    s.late_writes = false;
    s.late_flag_look.entries.clear();
    s.late_copied.clear(); // the batches have run: the game's pages have what they copied
    if (s.late_flags.empty()) {
        return;
    }
    if (s.copy_back_pipeline != VK_NULL_HANDLE) {
        s.late_flags.clear(); // the batches copied their pieces back themselves
        return;
    }
    const u64 piece_bytes = 4ull * Gcn::kWrittenPieceWords;
    std::vector<VkBufferCopy>& ranges = s.late_flags;
    std::sort(ranges.begin(), ranges.end(),
              [](const VkBufferCopy& a, const VkBufferCopy& b) { return a.srcOffset < b.srcOffset; });
    size_t last = 0;
    for (size_t i = 1; i < ranges.size(); ++i) { // batches share buffers: every piece once
        const u64 reach = ranges[last].srcOffset + ranges[last].size;
        if (ranges[i].srcOffset <= reach) {
            const u64 after = ranges[i].srcOffset + ranges[i].size;
            ranges[last].size += after > reach ? after - reach : 0;
        } else {
            ranges[++last] = ranges[i];
        }
    }
    ranges.resize(last + 1);
    std::vector<VkBufferCopy> back;
    for (const VkBufferCopy& range : ranges) {
        for (u64 piece = range.srcOffset / 4; piece < (range.srcOffset + range.size) / 4; ++piece) {
            if (s.written_flags_data[piece] == 0) {
                continue;
            }
            const u64 start = piece * piece_bytes;
            const u64 bytes = start + piece_bytes <= s.memory_size ? piece_bytes : s.memory_size - start;
            if (s.sparse && s.resident[start / s.sparse_block] != 1) {
                ++s.sparse_lost; // gpu_mirror_sparse: a program wrote where its place was not followed
                continue;
            }
            if (AddrSpace::CountWrittenPages(s.memory_base + start, bytes) != 0) {
                ++s.frame_write_conflicts; // the copy wipes what the game wrote there since the last look
                static bool warned = false;
                if (!warned) {
                    warned = true;
                    LOG_WARN(kLog, "a compute program and the game both wrote the 16 KiB of memory at %#llx "
                                   "between two looks: the game's writes there are lost (not handled yet)",
                             s.memory_base + start);
                }
            }
            if (!back.empty() && back.back().srcOffset + back.back().size == start) {
                back.back().size += bytes;
            } else {
                back.push_back(VkBufferCopy{start, start, bytes});
            }
            s.frame_copied_back += bytes;
        }
    }
    if (!back.empty()) {
        VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        Vk::vkResetCommandBuffer(s.side, 0);
        Vk::vkBeginCommandBuffer(s.side, &begin);
        Vk::vkCmdCopyBuffer(s.side, s.memory, s.host_memory, static_cast<u32>(back.size()), back.data());
        for (const VkBufferCopy& range : ranges) {
            Vk::vkCmdFillBuffer(s.side, s.written_flags, range.srcOffset, range.size, 0);
            Vk::vkCmdFillBuffer(s.side, s.written_lines, LineBytesAt(range.srcOffset), 64 * range.size, 0);
        }
        Vk::vkEndCommandBuffer(s.side);
        const u32 outer = s.wait_site; // counted apart, whoever asked for the wait
        s.wait_site = 6;
        SubmitAndWait(s, s.side, nullptr);
        s.wait_site = outer;
    }
    ranges.clear();
}

// A copy or a fill the command stream asks the GPU for (DMA_DATA), recorded for the card where the
// stream stands. The walker used to do these itself, in the game's pages, which meant waiting
// for the card every time (whatever was sent may write the source, the destination or the
// store): four full waits a frame in the tunnel, 7.8 of its 15 ms, for the particle systems'
// counters (the store's counter zeroed and copied out, four bytes each, and a 4-byte count of
// every system copied from its buffer into a table). The card has the game's memory and the
// store: it copies there, in order, and nothing waits.
// A destination in the game's memory is written twice, in the card's copy and in the game's own
// pages, so that the page is right whoever reads it and whichever way it is synchronised next;
// the batch counts as one that writes memory (the stream's writes the game can see wait for it),
// and a page of the game's that meets such a destination is not taken before the batch has run
// (SyncMemory, late_copied).
bool CardCopy(State& s, bool fill, bool from_store, u64 from, bool to_store, u64 to, u32 bytes, u32 value) {
    if (!s.enabled || s.broken || !Config::Get().gpu_card_copies || s.memory == VK_NULL_HANDLE ||
        s.store_buffer == VK_NULL_HANDLE || bytes == 0) {
        return false;
    }
    const auto place = [&s, bytes](bool store, u64 at, u64* offset) { // where it is in its buffer
        if (store) {
            *offset = at;
            return at + bytes <= 4ull * Gcn::kGlobalStoreWords;
        }
        *offset = at - s.memory_base;
        return at >= s.memory_base && at + bytes <= s.memory_base + s.memory_size;
    };
    u64 source = 0, destination = 0;
    if (!place(to_store, to, &destination) || (!fill && !place(from_store, from, &source))) {
        return false;
    }
    if (fill && ((destination | bytes) & 3) != 0) {
        return false; // the card fills whole words
    }
    if (!to_store && bytes > 4096) {
        // The game's pages get a card's copy only when its batch has run, and what reads large
        // blocks from those pages here (the texture cache) does not wait for that.
        return false;
    }
    if (!fill && from_store == to_store && source < destination + bytes && destination < source + bytes) {
        return false; // the two ends overlap
    }
    if (!fill && !from_store) {
        AskRange(s, from, bytes); // what the game wrote there itself reaches the card's copy first
    }
    if (!to_store && !(fill && value == 0)) { // gpu_mirror_sparse: zeros need no memory (they read zero)
        MakeResident(s, destination, bytes, false, "a card copy or fill");
    }
    if (!to_store) {
        CensusNote(s, true, destination, bytes);
    }
    if (!s.recording) {
        BeginRecording(s);
    }
    EndScope(s);
    // One barrier in front of a run of copies (what ran before them is seen), one after it
    // (EndCopyRun); between two copies of the run only when the later one reads or writes bytes
    // an earlier one wrote. The city asks for some 150 copies of 4 bytes a frame, one after the other.
    const auto meets_run = [&s](u64 where, u64 start, u64 count) {
        for (const auto& [place, from, to] : s.copy_run_written) {
            if (place == where && start < to && from < start + count) {
                return true;
            }
        }
        return false;
    };
    const u64 read_place = from_store ? 1 : 0, write_place = to_store ? 1 : 0;
    if (!s.copy_run) {
        VkMemoryBarrier before{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        before.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
        before.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
        Vk::vkCmdPipelineBarrier(Direct(s), VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1,
                                 &before, 0, nullptr, 0, nullptr);
        s.copy_run = true;
        s.copy_run_written.clear();
    } else if ((!fill && meets_run(read_place, source, bytes)) || meets_run(write_place, destination, bytes) ||
               (!to_store && meets_run(2, destination, bytes))) {
        VkMemoryBarrier between{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        between.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        between.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
        Vk::vkCmdPipelineBarrier(Direct(s), VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1,
                                 &between, 0, nullptr, 0, nullptr);
        s.copy_run_written.clear();
    }
    s.copy_run_written.push_back({write_place, destination, destination + bytes});
    if (!to_store && s.memory != s.host_memory) { // its second copy, into the game's pages
        s.copy_run_written.push_back({2ull, destination, destination + bytes});
    }
    const VkBuffer to_buffer = to_store ? s.store_buffer : s.memory;
    const bool to_game_too = !to_store && s.memory != s.host_memory;
    if (fill) {
        Vk::vkCmdFillBuffer(Direct(s), to_buffer, destination, bytes, value);
        if (to_game_too) {
            Vk::vkCmdFillBuffer(Direct(s), s.host_memory, destination, bytes, value);
        }
    } else {
        const VkBuffer from_buffer = from_store ? s.store_buffer : s.memory;
        const VkBufferCopy region{source, destination, bytes};
        Vk::vkCmdCopyBuffer(Direct(s), from_buffer, to_buffer, 1, &region);
        if (to_game_too) {
            Vk::vkCmdCopyBuffer(Direct(s), from_buffer, s.host_memory, 1, &region);
        }
        if (from_store && !to_store && from == kBokehGdsByte && bytes == sizeof(u32) &&
            Config::Get().pixel_stores) {
            // The bokeh instance count is also a guest memory word. EndCopyRun publishes it to
            // GPU readers, and this dependency makes it visible to the CPU after the batch fence.
            VkBufferMemoryBarrier host{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER};
            host.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
            host.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
            host.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            host.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            host.buffer = s.host_memory;
            host.offset = destination;
            host.size = bytes;
            Vk::vkCmdPipelineBarrier(Direct(s), VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0,
                                     0, nullptr, 1, &host, 0, nullptr);
        }
    }
    if (!to_store) {
        s.batch_writes = true; // the game may read it once it is told the batch has run
        if (to_game_too) {
            s.batch_copied.push_back({destination, destination + bytes});
        }
    }
    ++s.frame_card_copies;
    return true;
}

void ReadOcclusion(State& s, u32 batch_index);

// Waits for the batches that were sent ahead without waiting, if there are any, and brings what
// they wrote back to the game's pages. After it the staging buffer is free again.
void FinishAll(State& s) {
    DrainSender(s); // gpu_submit_thread: no fence below is still in the sender's hands
    if (!s.flying.empty() && SenderFailed()) {
        // A submission failed (s.broken is set): its fence never comes, nothing more is drawn. The
        // batches handed over before it may still be on the card (reading staged pages and quad
        // indices, writing the game's pages): the queue is waited for first (final review of
        // 21/11/2026). The failed one was never queued, and after the drain the queue is ours.
        Vk::vkQueueWaitIdle(s.g->queue);
        for (u32 n : s.flying) {
            s.batches[n].marks.clear();
            CompleteCardTextures(s, s.batches[n], false);
            s.batch_busy[n] = false;
        }
        s.flying.clear();
        s.flying_flags.clear();
        s.flying_unknown = 0;
    }
    if (!s.flying.empty()) {
        LARGE_INTEGER start, end, frequency;
        QueryPerformanceCounter(&start);
        const bool done = Check(s, Vk::vkWaitForFences(s.g->device, 1, &s.batches[s.flying.back()].fence, VK_TRUE,
                                                      UINT64_MAX), "vkWaitForFences");
        QueryPerformanceCounter(&end);
        QueryPerformanceFrequency(&frequency);
        AddWait(s, static_cast<double>(end.QuadPart - start.QuadPart) * 1000.0 / static_cast<double>(frequency.QuadPart));
        for (u32 n : s.flying) { // in the order they were sent
            CompleteCardTextures(s, s.batches[n], done);
            TakeTimes(s, s.batches[n].time_pool, s.batches[n].marks);
            s.batches[n].marks.clear();
            ReadOcclusion(s, n);
            s.batch_busy[n] = false;
        }
        s.flying.clear();
        s.flying_flags.clear();
        s.flying_unknown = 0;
    }
    s.prev_flying = s.prev_late_flags = s.prev_late_copied = 0;
    s.done_count = s.sent_count;
    s.stage_used = StageBase(s);
    // The quad indices are not given back here: a Flush may be between ending its batch and
    // sending it, and that batch still reads them. BeginRecording starts them again once nothing
    // sent is on its way.
    CopyBack(s);
}

// The batches of the frame before the one just sent are waited for (not the frame just sent),
// and what was kept on their account is let go: their times and occlusion counts are read, their
// places are free for new batches, and the parts of the memory they wrote count as written.
// With this, the card finishes one frame while the next is being recorded (PresentAhead).
void ReleasePrevious(State& s) {
    if (s.prev_flying == 0) {
        return;
    }
    DrainSender(s); // gpu_submit_thread: no fence below is still in the sender's hands
    if (SenderFailed()) {
        FinishAll(s); // lets go of everything without waiting for fences that never come
        return;
    }
    bool done;
    {
        WaitSite site(s, 1);
        LARGE_INTEGER start, end, frequency;
        QueryPerformanceCounter(&start);
        done = Check(s, Vk::vkWaitForFences(s.g->device, 1, &s.batches[s.flying[s.prev_flying - 1]].fence, VK_TRUE,
                                           UINT64_MAX), "vkWaitForFences");
        QueryPerformanceCounter(&end);
        QueryPerformanceFrequency(&frequency);
        AddWait(s, static_cast<double>(end.QuadPart - start.QuadPart) * 1000.0 / static_cast<double>(frequency.QuadPart));
    }
    for (size_t i = 0; i < s.prev_flying; ++i) { // in the order they were sent
        const u32 n = s.flying[i];
        CompleteCardTextures(s, s.batches[n], done);
        TakeTimes(s, s.batches[n].time_pool, s.batches[n].marks);
        s.batches[n].marks.clear();
        ReadOcclusion(s, n);
        s.batch_busy[n] = false;
        s.flying_unknown -= (s.flying_flags[i] & 2) != 0 ? 1 : 0;
    }
    s.flying.erase(s.flying.begin(), s.flying.begin() + static_cast<std::ptrdiff_t>(s.prev_flying));
    s.flying_flags.erase(s.flying_flags.begin(), s.flying_flags.begin() + static_cast<std::ptrdiff_t>(s.prev_flying));
    // With the card copying back by itself (the only way this is used) what those batches wrote
    // is in the game's pages now.
    if (!s.late_flag_look.entries.empty()) {
        auto& entries = s.late_flag_look.entries;
        assert(entries.size() == s.late_flags.size());
        entries.erase(entries.begin(), entries.begin() + static_cast<std::ptrdiff_t>(s.prev_late_flags));
    }
    s.late_flags.erase(s.late_flags.begin(), s.late_flags.begin() + static_cast<std::ptrdiff_t>(s.prev_late_flags));
    s.late_copied.erase(s.late_copied.begin(), s.late_copied.begin() + static_cast<std::ptrdiff_t>(s.prev_late_copied));
    s.prev_flying = s.prev_late_flags = s.prev_late_copied = 0;
    s.done_count = s.prev_sent_count;
    bool writes = false;
    for (const u8 flags : s.flying_flags) {
        writes = writes || (flags & 1) != 0;
    }
    s.late_writes = writes;
}

// Sends what was recorded to the card and waits for it, and for anything sent before.
//
// With reason 4 (the game is about to see a write of the command stream, a "settle" point) and
// a batch that leaves nothing for the renderer to read, the batch is sent without waiting: the
// card works on it while the game prepares the next ones. That is safe because programs read
// the card's copy of the game's memory, and the bytes that bring it up to date for this batch
// were taken before this returns (SyncMemory); whatever the game writes from here on reaches
// the copy only after this batch, in order. A batch whose programs write the game's memory goes
// that way too (gpu_late_writes): what it wrote comes back with the next wait (CopyBack), and
// until then the command stream's writes wait as well (WritesLate), so the game is told "the
// GPU got this far" only once the memory is as the GPU left it, as on the PS4.
//
// `card_order`: the batch only has to run on the card before what is sent after it on the same
// queue (a texture's new pixels, whose copy waits on the card for every read before it), so it
// may go ahead as with reason 4; with nothing recorded, nothing is waited for.
void Flush(State& s, u32 reason = 0, bool card_order = false) {
    WaitSite site(s, reason == 4 || reason == 7 ? 3 : reason == 2 || reason == 3 ? 7 : reason == 5 ? 9 : reason == 6 ? 1 : 0);
    if (!s.recording) {
        if (!card_order) {
            FinishAll(s);
        }
        return;
    }
    EndScope(s);
    EndCopyRun(s);
    // What the batch's compute programs wrote into the card's copy of the game's memory has to
    // reach the game's pages. The programs flag the pieces they write; the flags of the buffers
    // they write through are read back with the batch, and the flagged pieces are copied after it.
    const u64 piece_bytes = 4ull * Gcn::kWrittenPieceWords;
    std::vector<VkBufferCopy> flag_ranges; // parts of the flags buffer, in bytes
    const size_t copy_back_ranges = s.copy_back.size();
    if (copy_back_ranges != 0) {
        std::sort(s.copy_back.begin(), s.copy_back.end());
        for (const auto& [start, end] : s.copy_back) {
            if (s.sparse && !AllResident(s, start, end)) {
                ++s.sparse_lost; // gpu_mirror_sparse: zeros from the card would reach the game's pages
                continue;
            }
            const u64 first = 4 * (start / piece_bytes), after = 4 * ((end + piece_bytes - 1) / piece_bytes);
            if (!flag_ranges.empty() && first <= flag_ranges.back().srcOffset + flag_ranges.back().size) {
                const u64 reach = flag_ranges.back().srcOffset + flag_ranges.back().size;
                flag_ranges.back().size += after > reach ? after - reach : 0;
            } else {
                flag_ranges.push_back(VkBufferCopy{first, first, after - first});
            }
        }
        if (s.copy_back_pipeline != VK_NULL_HANDLE) {
            // The card copies the flagged pieces back itself, at the end of the batch, and clears
            // their flags: no second trip to the card after this batch.
            const auto barrier = [&](VkPipelineStageFlags from, VkAccessFlags written, VkPipelineStageFlags to,
                                     VkAccessFlags used) {
                VkMemoryBarrier memory_barrier{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
                memory_barrier.srcAccessMask = written;
                memory_barrier.dstAccessMask = used;
                Vk::vkCmdPipelineBarrier(Direct(s), from, to, 0, 1, &memory_barrier, 0, nullptr, 0, nullptr);
            };
            barrier(VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT,
                    VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT);
            Vk::vkCmdBindPipeline(Direct(s), VK_PIPELINE_BIND_POINT_COMPUTE, s.copy_back_pipeline);
            Vk::vkCmdBindDescriptorSets(Direct(s), VK_PIPELINE_BIND_POINT_COMPUTE, s.layout, 0, 1, &s.memory_set, 0,
                                        nullptr);
            for (const VkBufferCopy& range : flag_ranges) {
                const u32 pieces[2] = {static_cast<u32>(range.srcOffset / 4), static_cast<u32>(range.size / 4)};
                Vk::vkCmdPushConstants(Direct(s), s.layout, kAllStages, 0, sizeof(pieces), pieces);
                Vk::vkCmdDispatch(Direct(s), pieces[1], 1, 1);
            }
            barrier(VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT,
                    VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_HOST_BIT,
                    VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_HOST_READ_BIT);
            for (const VkBufferCopy& range : flag_ranges) {
                Vk::vkCmdFillBuffer(Direct(s), s.written_flags, range.srcOffset, range.size, 0);
                Vk::vkCmdFillBuffer(Direct(s), s.written_lines, LineBytesAt(range.srcOffset), 64 * range.size, 0);
            }
            barrier(VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                    VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT);
        } else {
            Vk::vkCmdCopyBuffer(Direct(s), s.written_flags, s.written_flags_read,
                                static_cast<u32>(flag_ranges.size()), flag_ranges.data());
        }
        s.must_look.insert(s.must_look.end(), s.copy_back.begin(), s.copy_back.end());
        s.copy_back.clear();
    }
    MarkTime(s, false, true);
    Vk::vkEndCommandBuffer(Direct(s));
    s.recording = false;
    ++s.flush_count;
    ++s.flush_reasons[reason & 7];
    State::Batch& batch = s.batches[s.batch];
    const bool writes = !flag_ranges.empty() || s.batch_writes;
    if (writes) {
        StampWritten(s, flag_ranges, s.batch_copied);
    }
    const bool settle = reason == 4 || reason == 7 || card_order;
    const bool may_go_ahead = settle && Config::Get().gpu_async && !s.batch_must_finish &&
                              s.memory != s.host_memory && (!writes || Config::Get().gpu_late_writes);
    if (Config::Get().gpu_times && s.batch_notes.size() < 6000) { // one frame's batches, for the log
        LARGE_INTEGER now, frequency;
        QueryPerformanceCounter(&now);
        QueryPerformanceFrequency(&frequency);
        const double at = s.frame_start.QuadPart != 0 ? static_cast<double>(now.QuadPart - s.frame_start.QuadPart) *
                                                            1000.0 / static_cast<double>(frequency.QuadPart)
                                                      : 0.0;
        const char* why = may_go_ahead           ? ""
                          : !settle              ? ", waited for (not a settle point)"
                          : s.batch_must_finish  ? ", waited for (quads or must finish)"
                          : writes               ? ", waited for (writes memory)"
                                                 : ", waited for";
        char note[160];
        std::snprintf(note, sizeof(note), "[pass %u: %u draws at %.1f ms, reason %u%s%s%s%s] ", s.pass_number,
                      s.recorded_draws, at, reason, s.flush_by != nullptr ? " by " : "",
                      s.flush_by != nullptr ? s.flush_by : "", writes ? ", writes memory" : "", why);
        s.batch_notes += note;
    }
    if (may_go_ahead && s.flying.size() + 1 >= kBatches) {
        WaitSite full(s, 8);
        FinishAll(s); // no free batch to record the next one into
    }
    const u32 synced = SyncMemory(s, batch.sync, copy_back_ranges);
    if (may_go_ahead && synced != 2) {
        const VkCommandBuffer both[2] = {batch.sync, batch.commands};
        VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        submit.commandBufferCount = synced != 0 ? 2 : 1;
        submit.pCommandBuffers = synced != 0 ? both : &batch.commands;
        VkTimelineSemaphoreSubmitInfo raise{VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO};
        const u64 next_mark = s.timeline_sent + 1;
        VkSemaphore signals[2] = {};
        u64 signal_values[2] = {};
        u32 signal_count = 0;
        if (s.timeline != VK_NULL_HANDLE) {
            signals[signal_count] = s.timeline;
            signal_values[signal_count++] = next_mark;
            submit.pNext = &raise;
        }
        const VkPipelineStageFlags window_stage = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
        if (s.present_target != nullptr) { // the frame's picture goes into the window with this batch (PresentAhead)
            signals[signal_count++] = s.present_target->rendered;
            submit.waitSemaphoreCount = 1;
            submit.pWaitSemaphores = &s.present_target->acquired;
            submit.pWaitDstStageMask = &window_stage;
        }
        raise.signalSemaphoreValueCount = signal_count;
        raise.pSignalSemaphoreValues = signal_values;
        submit.signalSemaphoreCount = signal_count;
        submit.pSignalSemaphores = signals;
        Vk::vkResetFences(s.g->device, 1, &batch.fence);
        const auto* textures = batch.card_textures.empty() ? nullptr : &batch.card_textures;
        bool handed = true;
        if (SendOnHelper()) { // gpu_submit_thread: handed over by the batch sender, in order
            SendNote note;
            note.command_count = submit.commandBufferCount;
            for (u32 n = 0; n < note.command_count; ++n) {
                note.commands[n] = submit.pCommandBuffers[n];
            }
            note.signal_count = signal_count;
            for (u32 n = 0; n < signal_count; ++n) {
                note.signals[n] = signals[n];
                note.signal_values[n] = signal_values[n];
            }
            note.timeline = submit.pNext != nullptr;
            note.wait = submit.waitSemaphoreCount != 0 ? s.present_target->acquired : VK_NULL_HANDLE;
            note.fence = batch.fence;
            note.card_textures = textures;
            PostSend(s, note);
        } else {
            LARGE_INTEGER send_start, send_end, send_frequency;
            QueryPerformanceCounter(&send_start);
            const u64 submitted_at = textures ? Log::Microseconds() : 0;
            handed = Check(s, Vk::vkQueueSubmit(s.g->queue, 1, &submit, batch.fence), "vkQueueSubmit");
            if (handed) {
                TraceCardSubmit(textures, submitted_at);
            }
            QueryPerformanceCounter(&send_end);
            QueryPerformanceFrequency(&send_frequency);
            s.pace_send_ms += static_cast<double>(send_end.QuadPart - send_start.QuadPart) * 1000.0 /
                              static_cast<double>(send_frequency.QuadPart);
        }
        if (handed) {
            if (s.timeline != VK_NULL_HANDLE) {
                s.timeline_sent = next_mark;
            }
            if (s.census) {
                CensusSent(s, next_mark);
            }
            s.frame_submits += 1;
            ++s.frame_ahead;
            if (writes) { // what it writes goes back to the game's pages with the next wait
                s.late_flags.insert(s.late_flags.end(), flag_ranges.begin(), flag_ranges.end());
                if (s.copy_back_pipeline != VK_NULL_HANDLE &&
                    (Config::Get().gpu_late_done != 0 || Config::Get().gpu_late_memo != 0)) {
                    const u64 mark = s.timeline != VK_NULL_HANDLE ? next_mark : 0;
                    auto& entries = s.late_flag_look.entries;
                    entries.insert(entries.end(), flag_ranges.size(), LateFlagLook::Entry{mark});
                }
                s.late_copied.insert(s.late_copied.end(), s.batch_copied.begin(), s.batch_copied.end());
                s.late_writes = true;
                ++s.frame_late;
            }
            batch.marks = std::move(s.time_marks);
            batch.what.swap(s.recorded); // recorded is emptied when the next batch starts
            s.time_marks.clear();
            s.flying.push_back(s.batch);
            s.flying_flags.push_back(static_cast<u8>((writes ? 1 : 0) | (s.batch_unknown ? 2 : 0)));
            s.flying_unknown += s.batch_unknown ? 1 : 0;
            s.batch_busy[s.batch] = true;
            ++s.sent_count;
            for (u32 n = 0; n < kBatches; ++n) { // recording goes on in a batch that is not on its way
                if (!s.batch_busy[n]) {
                    s.batch = n;
                    break;
                }
            }
            s.commands = s.batches[s.batch].commands;
            s.time_pool = s.batches[s.batch].time_pool;
        }
        if (!handed) {
            CompleteCardTextures(s, batch, false);
        }
        return;
    }
    const auto* textures = batch.card_textures.empty() ? nullptr : &batch.card_textures;
    const bool sent = SubmitAndWait(s, s.commands, s.present_target, synced != 0 ? batch.sync : VK_NULL_HANDLE, textures);
    CompleteCardTextures(s, batch, sent);
    if (sent) {
        TakeTimes(s, s.time_pool, s.time_marks);
        s.late_flags.insert(s.late_flags.end(), flag_ranges.begin(), flag_ranges.end());
    }
    s.time_marks.clear();
    FinishAll(s); // the ones sent ahead ran before this one; what all of them wrote goes back
    ReadOcclusion(s, s.batch); // after theirs: counts go to the game in the order they were made
    if (!sent) {
        LOG_ERROR(kLog, "the card gave up on %zu draws of frame %llu; their programs:", s.recorded.size(),
                  s.frame);
        std::map<std::array<u64, 3>, u32> distinct;
        for (const auto& draw : s.recorded) {
            ++distinct[draw];
        }
        for (const auto& [draw, count] : distinct) {
            LOG_ERROR(kLog, "  vertex %#llx, pixel %#llx, into %#llx: %u draw(s)", draw[0], draw[1], draw[2],
                      count);
        }
    }
}

// A run of an occlusion query whose slots are all read: its sum becomes the query's count, unless
// a later run of the same query already gave one (counts only move forward).
void PublishOcclusion(State& s, u64 number, const State::OcclusionRun& run) {
    if (run.query == 0) {
        return; // no draw was counted: nothing to give
    }
    auto& [newest, count] = s.occlusion_count[run.query];
    if (number > newest) {
        newest = number;
        count = run.sum;
        s.occlusion_visible += run.sum != 0 ? 1 : 0;
    }
}

// What the occlusion slots of a batch counted, once the batch has run (or will never run: then
// its counts are lost), goes to their query runs.
void ReadOcclusion(State& s, u32 batch_index) {
    State::Batch& batch = s.batches[batch_index];
    for (const auto& [slot, number] : batch.occlusion) {
        u64 result[2] = {}; // the count, then whether it is there
        Vk::vkGetQueryPoolResults(s.g->device, s.occlusion_pool, slot, 1, sizeof(result), result, sizeof(result),
                                  VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WITH_AVAILABILITY_BIT);
        const auto found = s.occlusion_runs.find(number);
        if (found == s.occlusion_runs.end()) {
            continue;
        }
        State::OcclusionRun& run = found->second;
        if (result[1] != 0) {
            run.sum += result[0];
        } else {
            ++s.occlusion_lost; // the batch never ran
        }
        if (--run.waiting == 0 && run.closed) {
            PublishOcclusion(s, number, run);
            s.occlusion_runs.erase(found);
        }
    }
    batch.occlusion.clear();
}

// The batch about to be recorded and its occlusion slots (OcclusionDump): what they counted the
// last time it ran is read if it was not yet (FinishAll reads the batches it waited for, in the
// order they were sent), and they are reset for this recording. The pool is made with the first
// batch.
void StartOcclusion(State& s) {
    if (s.occlusion_pool == VK_NULL_HANDLE) {
        VkQueryPoolCreateInfo info{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
        info.queryType = VK_QUERY_TYPE_OCCLUSION;
        info.queryCount = kBatches * kOcclusionSlots;
        if (Vk::vkCreateQueryPool(s.g->device, &info, nullptr, &s.occlusion_pool) != VK_SUCCESS) {
            s.occlusion_pool = VK_NULL_HANDLE;
            return;
        }
    }
    ReadOcclusion(s, s.batch);
    s.occlusion_next = 0;
    Vk::vkCmdResetQueryPool(Direct(s), s.occlusion_pool, s.batch * kOcclusionSlots, kOcclusionSlots);
}

void BeginRecording(State& s) {
    if (s.census) { // gpu_queue_census: a batch sent another way (and waited for) is not counted
        s.census_ring = {};
        s.census_drawing = {};
        s.census_drawing_after = {};
    }
    s.copy_run = false; // the run of the batch before closed with it
    VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    Vk::vkResetCommandBuffer(Direct(s), 0);
    Vk::vkBeginCommandBuffer(Direct(s), &begin);
    StartOcclusion(s);
    const VkDescriptorSet sets[2] = {s.memory_set, s.texture_set};
    Vk::vkCmdBindDescriptorSets(Direct(s), VK_PIPELINE_BIND_POINT_GRAPHICS, s.layout, 0, 2, sets, 0,
                                nullptr);
    s.recording = true;
    s.in_scope = false;
    s.recorded_draws = 0;
    s.detile_used = 0; // what batches before read of the de-tiling buffer is waited for (RecordCardTexture)
    if (s.flying.empty()) {
        s.quad_index_used = QuadIndexBase(s); // nothing recorded or on its way reads the quad indices any more
        s.quad_args_used = QuadArgsBase(s);   // nor the scratch of indirect quads
        s.quad_scratch_indices_used = QuadScratchBase(s);
    }
    s.batch_must_finish = false;
    s.batch_writes = false;
    s.batch_unknown = false;
    s.batch_copied.clear();
    s.state_is_set = s.view_is_set = false; // a new command buffer starts with nothing set
    s.set_pipeline = VK_NULL_HANDLE;
    s.recorded.clear();
    if (Config::Get().gpu_times && s.g->timestamp_period > 0.0f) {
        if (s.time_pool == VK_NULL_HANDLE) {
            VkQueryPoolCreateInfo info{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
            info.queryType = VK_QUERY_TYPE_TIMESTAMP;
            info.queryCount = kTimeMarks;
            if (Vk::vkCreateQueryPool(s.g->device, &info, nullptr, &s.time_pool) != VK_SUCCESS) {
                s.time_pool = VK_NULL_HANDLE;
            }
            s.batches[s.batch].time_pool = s.time_pool;
        }
        if (s.time_pool != VK_NULL_HANDLE) {
            Vk::vkCmdResetQueryPool(Direct(s), s.time_pool, 0, kTimeMarks);
            s.time_marks.clear();
            MarkTime(s, false, true);
        }
    }
}

// Starts drawing into the pictures of `scope`, keeping what they hold.
void BeginScope(State& s, const Scope& scope, VkExtent2D extent = {kLargestSide, kLargestSide}) {
    EndScope(s);
    s.scope_feedback = false;
    VkRenderingAttachmentInfo colours[kMaxTargets] = {};
    u32 count = 0, width = extent.width, height = extent.height;
    const auto fit = [&](const Target& target) {
        width = target.width < width ? target.width : width;
        height = target.height < height ? target.height : height;
    };
    for (u32 n = 0; n < kMaxTargets; ++n) {
        colours[n].sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
        Target* target = scope.colours[n];
        if (target == nullptr) {
            continue;
        }
        // A picture a draw of this scope also reads stays in the layout made for that.
        const VkImageLayout layout = target->layout == VK_IMAGE_LAYOUT_ATTACHMENT_FEEDBACK_LOOP_OPTIMAL_EXT
                                         ? VK_IMAGE_LAYOUT_ATTACHMENT_FEEDBACK_LOOP_OPTIMAL_EXT
                                         : VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        MoveTo(Direct(s), *target, layout);
        s.scope_feedback = s.scope_feedback || layout != VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        colours[n].imageView = target->layer_views[scope.layers[n]];
        colours[n].imageLayout = layout;
        colours[n].loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
        colours[n].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        count = n + 1;
        fit(*target);
    }
    VkRenderingAttachmentInfo depth{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    VkRenderingInfo rendering{VK_STRUCTURE_TYPE_RENDERING_INFO};
    if (scope.depth != nullptr) {
        const VkImageLayout layout = scope.depth_read_only ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL
                                                           : VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
        MoveTo(Direct(s), *scope.depth, layout);
        depth.imageView = scope.depth->layer_views[scope.depth_layer];
        depth.imageLayout = layout;
        depth.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
        depth.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        rendering.pDepthAttachment = &depth;
        rendering.pStencilAttachment = &depth;
        fit(*scope.depth);
    }
    rendering.renderArea = VkRect2D{{0, 0}, {width, height}};
    rendering.layerCount = 1;
    rendering.colorAttachmentCount = count;
    rendering.pColorAttachments = colours;
    Vk::vkCmdBeginRendering(Direct(s), &rendering);
    s.in_scope = true;
    s.scope = scope;
    ++s.pass_scopes[s.pass_number];
}

// A blend control (CB_BLEND0_CONTROL..7) that is on and names a factor taken from the pixel
// program's second colour (15 to 18).
bool TwoColourBlend(u32 control) {
    if (((control >> 30) & 1) == 0) {
        return false;
    }
    const auto second = [](u32 factor) { return factor >= 15 && factor <= 18; };
    const bool separate = ((control >> 29) & 1) != 0;
    return second(control & 0x1F) || second((control >> 8) & 0x1F) ||
           (separate && (second((control >> 16) & 0x1F) || second((control >> 24) & 0x1F)));
}

VkBlendFactor BlendFactor(u32 factor, bool two_colours) {
    if (two_colours) {
        switch (factor) {
        case 15: return VK_BLEND_FACTOR_SRC1_COLOR;
        case 16: return VK_BLEND_FACTOR_ONE_MINUS_SRC1_COLOR;
        case 17: return VK_BLEND_FACTOR_SRC1_ALPHA;
        case 18: return VK_BLEND_FACTOR_ONE_MINUS_SRC1_ALPHA;
        default: break;
        }
    }
    switch (factor) {
    case 1: return VK_BLEND_FACTOR_ONE;
    case 2: return VK_BLEND_FACTOR_SRC_COLOR;
    case 3: return VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR;
    case 4: return VK_BLEND_FACTOR_SRC_ALPHA;
    case 5: return VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    case 6: return VK_BLEND_FACTOR_DST_ALPHA;
    case 7: return VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA;
    case 8: return VK_BLEND_FACTOR_DST_COLOR;
    case 9: return VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR;
    case 10: return VK_BLEND_FACTOR_SRC_ALPHA_SATURATE;
    case 13: return VK_BLEND_FACTOR_CONSTANT_COLOR;
    case 14: return VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_COLOR;
    case 19: return VK_BLEND_FACTOR_CONSTANT_ALPHA;
    case 20: return VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_ALPHA;
    default: return VK_BLEND_FACTOR_ZERO; // 0, and the two-colour factors where they cannot be used
    }
}

VkBlendOp BlendFunction(u32 function) {
    switch (function) {
    case 1: return VK_BLEND_OP_SUBTRACT;
    case 2: return VK_BLEND_OP_MIN;
    case 3: return VK_BLEND_OP_MAX;
    case 4: return VK_BLEND_OP_REVERSE_SUBTRACT;
    default: return VK_BLEND_OP_ADD;
    }
}

// `fragment` may be null: a draw that only writes depth needs no pixel stage.
VkPipeline CreatePipeline(State& s, VkShaderModule vertex, VkShaderModule fragment, const PipelineKey& key) {
    const Graphics& g = *s.g;
    VkPipelineShaderStageCreateInfo stages[2] = {};
    stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
    stages[0].module = vertex;
    stages[0].pName = "main";
    stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    stages[1].module = fragment;
    stages[1].pName = "main";
    VkPipelineVertexInputStateCreateInfo input{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    VkPipelineInputAssemblyStateCreateInfo assembly{
        VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    assembly.topology = key.topology;
    VkPipelineViewportDepthClipControlCreateInfoEXT clip{
        VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_DEPTH_CLIP_CONTROL_CREATE_INFO_EXT};
    clip.negativeOneToOne = VK_TRUE;
    VkPipelineViewportStateCreateInfo viewport{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    viewport.viewportCount = 1;
    viewport.scissorCount = 1;
    if (key.z_minus_w_to_w && g.depth_clip_control) {
        viewport.pNext = &clip;
    }
    VkPipelineRasterizationStateCreateInfo raster{
        VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    raster.polygonMode = VK_POLYGON_MODE_FILL;
    raster.cullMode = VK_CULL_MODE_NONE;
    raster.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
    raster.lineWidth = 1.0f;
    raster.depthClampEnable = key.depth_clamp ? VK_TRUE : VK_FALSE;
    raster.rasterizerDiscardEnable = key.capture ? VK_TRUE : VK_FALSE;
    VkPipelineMultisampleStateCreateInfo multisample{
        VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    multisample.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    VkPipelineDepthStencilStateCreateInfo depth{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    depth.maxDepthBounds = 1.0f;
    VkPipelineColorBlendAttachmentState attachments[kMaxTargets] = {};
    u32 count = 0;
    for (u32 n = 0; n < kMaxTargets; ++n) {
        if (key.formats[n] == VK_FORMAT_UNDEFINED) {
            continue;
        }
        VkPipelineColorBlendAttachmentState& a = attachments[n];
        a.colorWriteMask = (key.write_mask >> (4 * n)) & 0xF; // same bit order
        const u32 blend = key.blend[n];
        if (blend != 0) {
            const bool separate = ((blend >> 29) & 1) != 0;
            a.blendEnable = VK_TRUE;
            const bool two = key.pixel != nullptr && key.pixel->dual_source && n == 0; // the pixel program gives the second colour
            a.srcColorBlendFactor = BlendFactor(blend & 0x1F, two);
            a.colorBlendOp = BlendFunction((blend >> 5) & 7);
            a.dstColorBlendFactor = BlendFactor((blend >> 8) & 0x1F, two);
            a.srcAlphaBlendFactor = separate ? BlendFactor((blend >> 16) & 0x1F, two) : a.srcColorBlendFactor;
            a.alphaBlendOp = separate ? BlendFunction((blend >> 21) & 7) : a.colorBlendOp;
            a.dstAlphaBlendFactor = separate ? BlendFactor((blend >> 24) & 0x1F, two) : a.dstColorBlendFactor;
        }
        count = n + 1;
    }
    VkPipelineColorBlendStateCreateInfo blend{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    blend.attachmentCount = count;
    blend.pAttachments = attachments;
    // Everything a draw can change without needing another pipeline.
    std::vector<VkDynamicState> dynamic_states = {
        VK_DYNAMIC_STATE_VIEWPORT,           VK_DYNAMIC_STATE_SCISSOR,
        VK_DYNAMIC_STATE_DEPTH_TEST_ENABLE,  VK_DYNAMIC_STATE_DEPTH_WRITE_ENABLE,
        VK_DYNAMIC_STATE_DEPTH_COMPARE_OP,   VK_DYNAMIC_STATE_STENCIL_TEST_ENABLE,
        VK_DYNAMIC_STATE_STENCIL_OP,         VK_DYNAMIC_STATE_STENCIL_COMPARE_MASK,
        VK_DYNAMIC_STATE_STENCIL_WRITE_MASK, VK_DYNAMIC_STATE_STENCIL_REFERENCE,
        VK_DYNAMIC_STATE_CULL_MODE,          VK_DYNAMIC_STATE_FRONT_FACE,
        VK_DYNAMIC_STATE_DEPTH_BIAS_ENABLE,  VK_DYNAMIC_STATE_DEPTH_BIAS,
        VK_DYNAMIC_STATE_BLEND_CONSTANTS};
    if (g.depth_bounds) {
        dynamic_states.push_back(VK_DYNAMIC_STATE_DEPTH_BOUNDS_TEST_ENABLE);
        dynamic_states.push_back(VK_DYNAMIC_STATE_DEPTH_BOUNDS);
    }
    if (g.feedback_loop) {
        dynamic_states.push_back(VK_DYNAMIC_STATE_ATTACHMENT_FEEDBACK_LOOP_ENABLE_EXT);
    }
    VkPipelineDynamicStateCreateInfo dynamic{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    dynamic.dynamicStateCount = static_cast<u32>(dynamic_states.size());
    dynamic.pDynamicStates = dynamic_states.data();
    VkPipelineRenderingCreateInfo rendering{VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
    VkGraphicsPipelineCreateInfo info{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    info.pNext = &rendering;
    info.pStages = stages;
    info.pVertexInputState = &input;
    info.pInputAssemblyState = &assembly;
    info.pRasterizationState = &raster;
    info.layout = s.layout;
    info.stageCount = fragment != VK_NULL_HANDLE ? 2 : 1;
    if (!key.capture) {
        rendering.colorAttachmentCount = count;
        rendering.pColorAttachmentFormats = key.formats.data();
        rendering.depthAttachmentFormat = key.depth ? kDepthFormat : VK_FORMAT_UNDEFINED;
        rendering.stencilAttachmentFormat = rendering.depthAttachmentFormat;
        info.pViewportState = &viewport;
        info.pMultisampleState = &multisample;
        info.pDepthStencilState = &depth;
        info.pColorBlendState = &blend;
        info.pDynamicState = &dynamic;
    }
    VkPipeline pipeline = VK_NULL_HANDLE;
    const VkResult result =
        Vk::vkCreateGraphicsPipelines(g.device, s.pipeline_cache, 1, &info, nullptr, &pipeline);
    if (result != VK_SUCCESS) {
        LOG_WARN(kLog, "vkCreateGraphicsPipelines: %s", Vk::ResultName(result));
        return VK_NULL_HANDLE;
    }
    return pipeline;
}

// The pipeline for `key`, made here and now.
VkPipeline MakePipeline(State& s, const PipelineKey& key) {
    VkPipeline pipeline = VK_NULL_HANDLE;
    const VkShaderModule vertex = CreateModule(s, key.vertex->spirv);
    const VkShaderModule fragment =
        key.pixel != nullptr ? CreateModule(s, key.pixel->spirv) : VK_NULL_HANDLE;
    if (vertex != VK_NULL_HANDLE && (key.pixel == nullptr || fragment != VK_NULL_HANDLE)) {
        pipeline = CreatePipeline(
            s, vertex, key.pixel != nullptr ? fragment : key.stand_in ? s.stand_in : VK_NULL_HANDLE, key);
    }
    if (vertex != VK_NULL_HANDLE) {
        Vk::vkDestroyShaderModule(s.g->device, vertex, nullptr);
    }
    if (fragment != VK_NULL_HANDLE) {
        Vk::vkDestroyShaderModule(s.g->device, fragment, nullptr);
    }
    return pipeline;
}

// The size of a program's code with the 28-byte description after it ("OrbShdr"): the code's
// second word says how far away the description is, in 8-byte steps. 0 when there is none.
u32 CodeBytes(u64 program) {
    const auto readable = [](u64 address, u64 size) {
        Kernel::Memory::Mapping mapping;
        return Kernel::Memory::Find(address, &mapping) && !mapping.reserved_only &&
               address + size <= mapping.address + mapping.size;
    };
    if (!readable(program, 8)) {
        return 0;
    }
    const u32* code = reinterpret_cast<const u32*>(program);
    const u64 description = program + (static_cast<u64>(code[1]) + 1) * 8;
    if (code[1] >= (1u << 20) || !readable(program, description + 28 - program) ||
        std::memcmp(reinterpret_cast<const void*>(description), "OrbShdr", 7) != 0) {
        return 0;
    }
    return static_cast<u32>(description + 28 - program);
}

// A record of the cache of compute programs (Prepared): everything a compute program's
// translation depends on. The game loads the same program at several places, and its name (the
// hash, RecordHash) leaves the address out; the address is kept for the few programs that read
// their own (Gcn::Translation::uses_address), whose translation is only good there.
//   0  "SSNC", version   8  address   16  ComputeSetup: threads x, y, z, group number axes,
//   first system register, shared words, 32 texture kinds, wave votes, lockstep, two spare bytes
//   76 code bytes   80 the code and its description
constexpr u32 kRecordMagic = 0x434E5353; // "SSNC"
constexpr u32 kRecordVersion = 1;
constexpr size_t kRecordHeader = 80;

std::vector<u8> RecordOf(u64 address, const Gcn::ComputeSetup& setup, const u8* code, u32 code_bytes) {
    std::vector<u8> record(kRecordHeader + code_bytes, 0);
    const auto put = [&record](size_t at, u32 value) { std::memcpy(record.data() + at, &value, 4); };
    put(0, kRecordMagic);
    put(4, kRecordVersion);
    put(8, static_cast<u32>(address));
    put(12, static_cast<u32>(address >> 32));
    for (u32 k = 0; k < 3; ++k) {
        put(16 + 4 * k, setup.threads[k]);
    }
    put(28, setup.group_number_axes);
    put(32, setup.first_system_register);
    put(36, setup.shared_words);
    std::memcpy(record.data() + 40, setup.texture_kind, Gcn::kMaxProgramTextures);
    record[72] = setup.wave_votes ? 1 : 0;
    record[73] = setup.lockstep ? 1 : 0;
    put(76, code_bytes);
    std::memcpy(record.data() + kRecordHeader, code, code_bytes);
    return record;
}

bool ParseRecord(const std::vector<u8>& record, u64* address, Gcn::ComputeSetup* setup) {
    const auto get = [&record](size_t at) {
        u32 value;
        std::memcpy(&value, record.data() + at, 4);
        return value;
    };
    if (record.size() < kRecordHeader || get(0) != kRecordMagic || get(4) != kRecordVersion ||
        get(76) != record.size() - kRecordHeader) {
        return false;
    }
    *address = get(8) | (static_cast<u64>(get(12)) << 32);
    *setup = Gcn::ComputeSetup{};
    for (u32 k = 0; k < 3; ++k) {
        setup->threads[k] = get(16 + 4 * k);
    }
    setup->group_number_axes = get(28);
    setup->first_system_register = get(32);
    setup->shared_words = get(36);
    std::memcpy(setup->texture_kind, record.data() + 40, Gcn::kMaxProgramTextures);
    setup->wave_votes = record[72] != 0;
    setup->lockstep = record[73] != 0;
    return true;
}

// All of the record but the address.
u64 RecordHash(const std::vector<u8>& record) {
    u64 hash = 0xCBF29CE484222325ull;
    for (size_t i = 0; i < record.size(); ++i) {
        if (i < 8 || i >= 16) {
            hash = (hash ^ record[i]) * 0x100000001B3ull;
        }
    }
    return hash;
}

// All of the record, the address too: the name of the record of a program that reads its own
// address (Gcn::Translation::uses_address), which is kept once per place it runs at.
u64 RecordHashAt(const std::vector<u8>& record) {
    u64 hash = 0xCBF29CE484222325ull ^ 0x5A17;
    for (const u8 byte : record) {
        hash = (hash ^ byte) * 0x100000001B3ull;
    }
    return hash;
}

std::wstring CacheFolder() { return Config::Get().root_dir + L"\\local\\cache\\" + Config::Get().gpu_cache_name; }

bool WriteWhole(const std::wstring& path, const void* data, size_t bytes);

// Keeps a record for the next runs: written under another name first, so that a run stopped
// halfway never leaves a file whose name does not match what is in it.
bool KeepRecord(u64 hash, const std::vector<u8>& record) {
    const std::wstring folder = CacheFolder();
    std::error_code ignored;
    std::filesystem::create_directories(folder, ignored);
    wchar_t name[40];
    std::swprintf(name, std::size(name), L"\\%016llx.bin", hash);
    return WriteWhole(folder + name, record.data(), record.size());
}

// ---- Graphics pipelines kept between runs ----
// Making a graphics pipeline takes the driver from a millisecond (its own cache) to a few tenths
// of a second, and until it is ready its draws are left out: an effect or an object shows a frame
// or more late the first time in every run. A pipeline is made only from the two translated
// programs and a few fields of its key (CreatePipeline), so each one made is kept in
// local\cache\<name>\graphics: <hash>.bin (header below) names its programs, which are kept once
// each (vs_<hash>.spv, ps_<hash>.spv). The next start makes them all on the helper threads, behind
// everything else, and a draw whose pipeline is among them shares it (SharedPipeline). The
// names are hashes of the content, so a changed translation simply never meets an old record.
//   0 "SSNG", version   8 flags: 1 depth, 2 depth clamp, 4 stand-in, 8 z from -w, 16 two-colour
//   blend, 32 a pixel program   12 topology   16 write mask   20 formats[8]   52 blend[8]
//   84 the vertex program's hash (8 bytes)   92 the pixel program's (8)   100: end
constexpr u32 kPipelineRecordMagic = 0x474E5353; // "SSNG"
constexpr u32 kPipelineRecordVersion = 1;
constexpr size_t kPipelineRecordBytes = 100;

u64 Mix(u64 hash, u64 value);

u64 SpirvHash(const std::vector<u32>& words) {
    u64 hash = 0xCBF29CE484222325ull ^ words.size();
    for (const u32 word : words) {
        hash = (hash ^ word) * 0x100000001B3ull;
    }
    return hash;
}

// Everything CreatePipeline makes a pipeline from, as one number (0 is never given).
u64 PipelineContentHash(const PipelineKey& key, u64 vertex_hash, u64 pixel_hash) {
    u64 hash = Mix(Mix(0xCBF29CE484222325ull ^ 0x6A11, vertex_hash), pixel_hash);
    for (u32 n = 0; n < kMaxTargets; ++n) {
        hash = Mix(Mix(hash, static_cast<u64>(key.formats[n])), key.blend[n]);
    }
    const u32 flags = (key.depth ? 1 : 0) | (key.depth_clamp ? 2 : 0) | (key.stand_in ? 4 : 0) |
                      (key.z_minus_w_to_w ? 8 : 0) | (key.pixel != nullptr && key.pixel->dual_source ? 16 : 0) |
                      (key.pixel != nullptr ? 32 : 0);
    hash = Mix(Mix(Mix(hash, flags), static_cast<u64>(key.topology)), key.write_mask);
    return hash != 0 ? hash : 1;
}

// The content hash of a draw's key (the game's thread: the programs' hashes are worked out once).
u64 PipelineContentHash(const PipelineKey& key) {
    if (key.capture || key.vertex == nullptr) {
        return 0; // translator_check's pipelines are not kept
    }
    if (key.vertex->spirv_hash == 0) {
        key.vertex->spirv_hash = SpirvHash(key.vertex->spirv);
    }
    if (key.pixel != nullptr && key.pixel->spirv_hash == 0) {
        key.pixel->spirv_hash = SpirvHash(key.pixel->spirv);
    }
    return PipelineContentHash(key, key.vertex->spirv_hash, key.pixel != nullptr ? key.pixel->spirv_hash : 0);
}

void SetPipeline(Pipeline& draw, VkPipeline pipeline, u8 state) {
    draw.pipeline.store(pipeline, std::memory_order_relaxed);
    draw.state.store(state, std::memory_order_release);
}

// Only cold lookups and publication take this lock. Neither map erases its entries.
std::pair<PipelineContent*, bool> SharedPipeline(State& s, u64 content, Pipeline* draw = nullptr) {
    AcquireSRWLockExclusive(&s.pipeline_content_lock);
    const auto [at, added] = s.pipeline_content.try_emplace(content);
    PipelineContent& entry = at->second;
    if (draw != nullptr) {
        if (entry.state == Pipeline::kWaiting) {
            entry.waiting.push_back(draw);
        } else {
            SetPipeline(*draw, entry.pipeline, entry.state);
        }
    }
    ReleaseSRWLockExclusive(&s.pipeline_content_lock);
    return {&entry, added};
}

void PublishPipeline(State& s, PipelineContent& entry, VkPipeline pipeline) {
    const u8 state = pipeline != VK_NULL_HANDLE ? Pipeline::kReady : Pipeline::kRefused;
    AcquireSRWLockExclusive(&s.pipeline_content_lock);
    entry.pipeline = pipeline;
    entry.state = state;
    const std::vector<Pipeline*> waiting = std::move(entry.waiting);
    ReleaseSRWLockExclusive(&s.pipeline_content_lock);
    for (Pipeline* draw : waiting) {
        SetPipeline(*draw, pipeline, state);
    }
}

std::wstring GraphicsFolder() { return CacheFolder() + L"\\graphics"; }

bool WriteWhole(const std::wstring& path, const void* data, size_t bytes) {
    const std::wstring partial = path + L".part";
    const HANDLE file = CreateFileW(partial.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL,
                                    nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        return false;
    }
    DWORD written = 0;
    const bool whole = WriteFile(file, data, static_cast<DWORD>(bytes), &written, nullptr) && written == bytes;
    CloseHandle(file);
    return whole && MoveFileExW(partial.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING);
}

bool ReadWhole(const std::wstring& path, std::vector<u8>* out, u64 most) {
    const HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                                    FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        return false;
    }
    LARGE_INTEGER size{};
    bool ok = GetFileSizeEx(file, &size) && size.QuadPart > 0 && static_cast<u64>(size.QuadPart) <= most;
    if (ok) {
        out->resize(static_cast<size_t>(size.QuadPart));
        DWORD read = 0;
        ok = ReadFile(file, out->data(), static_cast<DWORD>(out->size()), &read, nullptr) && read == out->size();
    }
    CloseHandle(file);
    return ok;
}

// A program of a kept pipeline, once per content (a helper thread, after the pipeline was made).
void KeepProgram(const wchar_t* stage, u64 hash, const std::vector<u32>& words) {
    wchar_t name[48];
    std::swprintf(name, std::size(name), L"\\%ls_%016llx.spv", stage, static_cast<unsigned long long>(hash));
    const std::wstring path = GraphicsFolder() + name;
    if (GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES) {
        WriteWhole(path, words.data(), words.size() * sizeof(u32));
    }
}

// Keeps the record of a pipeline just made for a draw (a helper thread).
void KeepPipelineRecord(State& s, const PipelineKey& key, u64 content) {
    if (content == 0 || !Config::Get().gpu_shader_cache) {
        return;
    }
    wchar_t name[40];
    std::swprintf(name, std::size(name), L"\\%016llx.bin", static_cast<unsigned long long>(content));
    const std::wstring path = GraphicsFolder() + name;
    if (GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES) {
        return;
    }
    std::error_code ignored;
    std::filesystem::create_directories(GraphicsFolder(), ignored);
    const u64 vertex_hash = SpirvHash(key.vertex->spirv);
    const u64 pixel_hash = key.pixel != nullptr ? SpirvHash(key.pixel->spirv) : 0;
    KeepProgram(L"vs", vertex_hash, key.vertex->spirv);
    if (key.pixel != nullptr) {
        KeepProgram(L"ps", pixel_hash, key.pixel->spirv);
    }
    u8 record[kPipelineRecordBytes] = {};
    const auto put = [&record](size_t at, u32 value) { std::memcpy(record + at, &value, 4); };
    put(0, kPipelineRecordMagic);
    put(4, kPipelineRecordVersion);
    put(8, (key.depth ? 1 : 0) | (key.depth_clamp ? 2 : 0) | (key.stand_in ? 4 : 0) | (key.z_minus_w_to_w ? 8 : 0) |
               (key.pixel != nullptr && key.pixel->dual_source ? 16 : 0) | (key.pixel != nullptr ? 32 : 0));
    put(12, static_cast<u32>(key.topology));
    put(16, key.write_mask);
    for (u32 n = 0; n < kMaxTargets; ++n) {
        put(20 + 4 * n, static_cast<u32>(key.formats[n]));
        put(52 + 4 * n, key.blend[n]);
    }
    std::memcpy(record + 84, &vertex_hash, 8);
    std::memcpy(record + 92, &pixel_hash, 8);
    if (WriteWhole(path, record, sizeof(record))) {
        s.premade_kept.fetch_add(1, std::memory_order_relaxed);
    }
}

// One record of the start's backlog (a helper thread, jobs_lock given back): its pipeline, made
// and kept for the draw that will want it. Records whose content does not add up are left alone.
void RunPremadeJob(State& s, const std::wstring& path) {
    std::vector<u8> record;
    if (!ReadWhole(path, &record, kPipelineRecordBytes) || record.size() != kPipelineRecordBytes) {
        return;
    }
    const auto get = [&record](size_t at) {
        u32 value;
        std::memcpy(&value, record.data() + at, 4);
        return value;
    };
    if (get(0) != kPipelineRecordMagic || get(4) != kPipelineRecordVersion) {
        return;
    }
    const u32 flags = get(8);
    u64 vertex_hash = 0, pixel_hash = 0;
    std::memcpy(&vertex_hash, record.data() + 84, 8);
    std::memcpy(&pixel_hash, record.data() + 92, 8);
    const auto program = [](const wchar_t* stage, u64 hash, std::vector<u32>* words) {
        wchar_t name[48];
        std::swprintf(name, std::size(name), L"\\%ls_%016llx.spv", stage, static_cast<unsigned long long>(hash));
        std::vector<u8> bytes;
        if (!ReadWhole(GraphicsFolder() + name, &bytes, 64ull << 20) || bytes.size() % 4 != 0) {
            return false;
        }
        words->resize(bytes.size() / 4);
        std::memcpy(words->data(), bytes.data(), bytes.size());
        return SpirvHash(*words) == hash;
    };
    VertexVariant vertex;
    PixelVariant pixel;
    if (!program(L"vs", vertex_hash, &vertex.spirv) || ((flags & 32) != 0 && !program(L"ps", pixel_hash, &pixel.spirv))) {
        return;
    }
    pixel.dual_source = (flags & 16) != 0;
    PipelineKey key;
    key.vertex = &vertex;
    key.pixel = (flags & 32) != 0 ? &pixel : nullptr;
    key.depth = (flags & 1) != 0;
    key.depth_clamp = (flags & 2) != 0;
    key.stand_in = (flags & 4) != 0;
    key.z_minus_w_to_w = (flags & 8) != 0;
    key.topology = static_cast<VkPrimitiveTopology>(get(12));
    key.write_mask = get(16);
    for (u32 n = 0; n < kMaxTargets; ++n) {
        key.formats[n] = static_cast<VkFormat>(get(20 + 4 * n));
        key.blend[n] = get(52 + 4 * n);
    }
    const u64 content = PipelineContentHash(key, vertex_hash, pixel_hash);
    const std::wstring stem = std::filesystem::path(path).stem().native();
    if (std::wcstoull(stem.c_str(), nullptr, 16) != content) {
        return; // the file's name and what is in it disagree
    }
    const auto [entry, added] = SharedPipeline(s, content);
    if (!added) {
        return;
    }
    const VkPipeline pipeline = MakePipeline(s, key);
    PublishPipeline(s, *entry, pipeline);
    if (pipeline != VK_NULL_HANDLE) {
        s.premade_made.fetch_add(1, std::memory_order_relaxed);
    }
}

// The translations used by the start's preparation (PrepareAtStart: compute, vertex and pixel
// programs), in one file per translator (local\cache\<name>\translations\prepared_<stamp>.bin):
// the next start reads them all at once, instead of translating each one or opening a file for
// it. Taken from and added to only while the preparation runs (`collecting`). The records are
// those of the translations' own files (SSNV, SSNT; compute programs: ComputeRecordOf).
//   0 "SSNB", version   8 TranslatorStamp   16 a hash of the game's folders and gpu_spirv_salt
//   24: entries: kind (4 bytes: 0 vertex, 1 pixel, 2 compute, 3 a recipe's two translation keys,
//   by the recipe's name), the record's bytes (4), its key (8), the record
struct TranslationBundle {
    std::mutex mutex;
    bool collecting = false;
    std::unordered_map<u64, std::vector<u8>> have[4]; // read from the file
    std::unordered_map<u64, std::vector<u8>> used[4]; // used by this preparation: the next file
    u32 added = 0;                                    // of those, the ones that were not in the file
};

TranslationBundle& Bundle() {
    static TranslationBundle bundle;
    return bundle;
}

// A record of the bundle (it goes into the next one too). False: not there, or not collecting.
bool TakeBundled(u32 kind, u64 key, std::vector<u8>* record) {
    TranslationBundle& b = Bundle();
    std::lock_guard guard(b.mutex);
    if (!b.collecting || key == 0) {
        return false;
    }
    if (const auto found = b.used[kind].find(key); found != b.used[kind].end()) {
        *record = found->second;
        return true;
    }
    const auto found = b.have[kind].find(key);
    if (found == b.have[kind].end()) {
        return false;
    }
    *record = found->second;
    b.used[kind].emplace(key, std::move(found->second));
    b.have[kind].erase(found);
    return true;
}

void AddBundled(u32 kind, u64 key, const std::vector<u8>& record) {
    TranslationBundle& b = Bundle();
    std::lock_guard guard(b.mutex);
    if (b.collecting && key != 0 && b.used[kind].emplace(key, record).second) {
        ++b.added;
    }
}

u64 TranslatorStamp();

// The name of a compute program's translation in the bundle: its record's name (Prepared::hash)
// with what else the translation depends on (the translator, gpu_spirv_salt, SetLineFlags). 0
// (not kept) with gpu_spirv_override, whose SPIR-V may not come from the translator.
u64 ComputeBundleKey(const State& s, u64 record_hash) {
    if (TranslatorStamp() == 0 || Config::Get().gpu_spirv_override) {
        return 0;
    }
    const u64 key = Mix(Mix(Mix(Mix(0xCBF29CE484222325ull ^ 0x43, TranslatorStamp()), Config::Get().gpu_spirv_salt),
                            s.copy_back_pipeline != VK_NULL_HANDLE ? 1 : 0),
                        record_hash);
    return key != 0 ? key : 1;
}

// A compute program's translation as the bundle keeps it:
//   0 "SSNK", version   8 address (8 bytes)   16 flags (1 reads its own address, 2 stores through
//   formats)   20 instructions   24 blocks   28 textures written   32 flow-fallback bytes
//   36 SPIR-V words   40: the textures written, the text, the SPIR-V
constexpr u32 kComputeTranslationMagic = 0x4B4E5353; // "SSNK"
constexpr size_t kComputeTranslationHeader = 40;

std::vector<u8> ComputeRecordOf(u64 address, const Gcn::Translation& t) {
    std::vector<u8> record(kComputeTranslationHeader + t.stored.size() + t.flow_fallback.size() + 4 * t.spirv.size());
    const auto put = [&record](size_t at, u32 value) { std::memcpy(record.data() + at, &value, 4); };
    put(0, kComputeTranslationMagic);
    put(4, 1);
    std::memcpy(record.data() + 8, &address, 8);
    put(16, (t.uses_address ? 1 : 0) | (t.stores_formatted ? 2 : 0));
    put(20, t.instructions);
    put(24, t.blocks);
    put(28, static_cast<u32>(t.stored.size()));
    put(32, static_cast<u32>(t.flow_fallback.size()));
    put(36, static_cast<u32>(t.spirv.size()));
    u8* at = record.data() + kComputeTranslationHeader;
    if (!t.stored.empty()) {
        std::memcpy(at, t.stored.data(), t.stored.size());
    }
    at += t.stored.size();
    if (!t.flow_fallback.empty()) {
        std::memcpy(at, t.flow_fallback.data(), t.flow_fallback.size());
    }
    at += t.flow_fallback.size();
    std::memcpy(at, t.spirv.data(), 4 * t.spirv.size());
    return record;
}

bool ParseComputeRecord(const std::vector<u8>& record, u64* address, Gcn::Translation* t) {
    if (record.size() < kComputeTranslationHeader) {
        return false;
    }
    const auto get = [&record](size_t at) {
        u32 value;
        std::memcpy(&value, record.data() + at, 4);
        return value;
    };
    const u64 stored = get(28), text = get(32), words = get(36);
    if (get(0) != kComputeTranslationMagic || get(4) != 1 || words == 0 ||
        record.size() != kComputeTranslationHeader + stored + text + 4 * words) {
        return false;
    }
    std::memcpy(address, record.data() + 8, 8);
    t->uses_address = (get(16) & 1) != 0;
    t->stores_formatted = (get(16) & 2) != 0;
    t->instructions = get(20);
    t->blocks = get(24);
    const u8* at = record.data() + kComputeTranslationHeader;
    t->stored.assign(at, at + stored);
    at += stored;
    t->flow_fallback.assign(reinterpret_cast<const char*>(at), text);
    at += text;
    t->spirv.resize(words);
    std::memcpy(t->spirv.data(), at, 4 * words);
    t->ok = true;
    return true;
}

// Translates a record (or takes its translation from the start's bundle) and makes its pipeline,
// on whichever thread took it (TakePrepared, a helper, or the start's preparation).
void RunPrepared(State& s, Prepared& p) {
    LARGE_INTEGER start, end, frequency;
    QueryPerformanceCounter(&start);
    u64 address = 0;
    Gcn::Translation translation;
    const u64 bundle_key = ComputeBundleKey(s, p.hash);
    std::vector<u8> bundled;
    if (!TakeBundled(2, bundle_key, &bundled) || !ParseComputeRecord(bundled, &address, &translation)) {
        translation = Gcn::Translation{};
        std::vector<u8> record = p.record; // seen ahead; else in its file
        const HANDLE file = record.empty() ? CreateFileW(p.file.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                                                         OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr)
                                           : INVALID_HANDLE_VALUE;
        if (file != INVALID_HANDLE_VALUE) {
            LARGE_INTEGER size{};
            if (GetFileSizeEx(file, &size) && size.QuadPart >= static_cast<LONGLONG>(kRecordHeader) &&
                size.QuadPart < (16 << 20)) {
                record.resize(static_cast<size_t>(size.QuadPart));
                DWORD read = 0;
                if (!ReadFile(file, record.data(), static_cast<DWORD>(record.size()), &read, nullptr) ||
                    read != record.size()) {
                    record.clear();
                }
            }
            CloseHandle(file);
        }
        Gcn::ComputeSetup setup{};
        if (ParseRecord(record, &address, &setup) &&
            (RecordHash(record) == p.hash || RecordHashAt(record) == p.hash)) {
            const Gcn::CodeImage image{address, record.data() + kRecordHeader, record.size() - kRecordHeader};
            Gcn::SetCodeImage(&image);
            translation = Gcn::TranslateComputeProgram(address, setup);
            Gcn::SetCodeImage(nullptr);
            if (translation.ok) {
                OverrideSpirv(address, &translation.spirv);
                AddBundled(2, bundle_key, ComputeRecordOf(address, translation));
            }
        }
    }
    VkPipeline pipeline = VK_NULL_HANDLE;
    if (translation.ok) {
        const VkShaderModule module = CreateModule(s, translation.spirv);
        if (module != VK_NULL_HANDLE) {
            VkComputePipelineCreateInfo info{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
            info.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
            info.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
            info.stage.module = module;
            info.stage.pName = "main";
            info.layout = s.layout;
            info.flags = s.g->pipeline_stats ? VK_PIPELINE_CREATE_CAPTURE_STATISTICS_BIT_KHR : 0;
            LARGE_INTEGER made_from, made_to;
            QueryPerformanceCounter(&made_from);
            if (Vk::vkCreateComputePipelines(s.g->device, s.pipeline_cache, 1, &info, nullptr, &pipeline) !=
                VK_SUCCESS) {
                pipeline = VK_NULL_HANDLE;
            }
            if (s.g->pipeline_stats) {
                LogPipelineStats(s.g->device, pipeline, address);
            }
            QueryPerformanceCounter(&made_to);
            LARGE_INTEGER ticks;
            QueryPerformanceFrequency(&ticks);
            p.driver_ms = static_cast<double>(made_to.QuadPart - made_from.QuadPart) * 1000.0 / ticks.QuadPart;
            Vk::vkDestroyShaderModule(s.g->device, module, nullptr);
        }
        p.address = address;
        p.uses_address = translation.uses_address;
        p.stores_formatted = translation.stores_formatted;
        p.stored = std::move(translation.stored);
        p.instructions = translation.instructions;
        p.blocks = translation.blocks;
        p.words = translation.spirv.size();
        p.flow_fallback = std::move(translation.flow_fallback);
    }
    p.pipeline = pipeline;
    (pipeline != VK_NULL_HANDLE ? s.prepared_made : s.prepared_failed).fetch_add(1, std::memory_order_relaxed);
    QueryPerformanceCounter(&end);
    QueryPerformanceFrequency(&frequency);
    s.prepare_microseconds.fetch_add(static_cast<u64>((end.QuadPart - start.QuadPart) * 1000000 / frequency.QuadPart),
                                     std::memory_order_relaxed);
    if (p.scanned) {
        s.scan_done.fetch_add(1, std::memory_order_relaxed);
    }
    p.state.store(Prepared::kDone, std::memory_order_release);
    p.state.notify_all();
}

// The game's thread needs a prepared pipeline now: it makes it itself when no helper has begun
// it, else waits for that helper. Never later than making it from the start.
// Returns true when it had to wait for a helper.
bool TakePrepared(State& s, Prepared& p) {
    u8 state = Prepared::kQueued;
    if (p.state.compare_exchange_strong(state, Prepared::kRunning, std::memory_order_acq_rel)) {
        RunPrepared(s, p);
        return false;
    }
    const bool waited = state != Prepared::kDone;
    while (state != Prepared::kDone) {
        p.state.wait(state, std::memory_order_acquire);
        state = p.state.load(std::memory_order_acquire);
    }
    return waited;
}

// `only_held` (not null): one of the extra helpers that work only while the game's thread waits
// for programs (HoldForPrograms): the game's own threads are idle then, so their processors are free.
// One job of the draws, a translation before a pipeline (a pipeline waits for its programs). Called
// with jobs_lock held and one of the two queues not empty; gives the lock back.
void RunDrawJob(State& s) {
    LARGE_INTEGER frequency, start, end;
    QueryPerformanceFrequency(&frequency);
    if (!s.translate_jobs.empty()) {
        const std::function<void()> translate = std::move(s.translate_jobs.front());
        s.translate_jobs.pop_front();
        ReleaseSRWLockExclusive(&s.jobs_lock);
        QueryPerformanceCounter(&start);
        translate();
        QueryPerformanceCounter(&end);
        s.translate_microseconds.fetch_add(
            static_cast<u64>((end.QuadPart - start.QuadPart) * 1000000 / frequency.QuadPart),
            std::memory_order_relaxed);
        s.draw_jobs_done.fetch_add(1, std::memory_order_release);
        return;
    }
    const Job job = s.jobs.front();
    s.jobs.pop_front();
    ReleaseSRWLockExclusive(&s.jobs_lock);
    QueryPerformanceCounter(&start);
    const VkPipeline pipeline = MakePipeline(s, job.key);
    QueryPerformanceCounter(&end);
    s.driver_microseconds.fetch_add(
        static_cast<u64>((end.QuadPart - start.QuadPart) * 1000000 / frequency.QuadPart),
        std::memory_order_relaxed);
    if (pipeline == VK_NULL_HANDLE) {
        LOG_WARN(kLog, "the card did not take a pair of translated programs; their draws are "
                       "left out");
        s.refused.fetch_add(1, std::memory_order_relaxed);
    } else {
        s.made.fetch_add(1, std::memory_order_relaxed);
    }
    PublishPipeline(s, *job.pipeline, pipeline);
    s.draw_jobs_done.fetch_add(1, std::memory_order_release);
    if (pipeline != VK_NULL_HANDLE) {
        KeepPipelineRecord(s, job.key, job.content); // after the draw has it: the next runs make it at the start
    }
}

DWORD WINAPI PipelineHelper(void* only_held) {
    SetThreadDescription(GetCurrentThread(), only_held != nullptr ? L"pipeline helper (held)" : L"pipeline helper");
    State& s = GetState();
    LARGE_INTEGER frequency;
    QueryPerformanceFrequency(&frequency);
    for (;;) {
        AcquireSRWLockExclusive(&s.jobs_lock);
        if (only_held != nullptr) {
            while (!s.holding.load(std::memory_order_relaxed) ||
                   (s.prepare_jobs.empty() && s.translate_jobs.empty() && s.jobs.empty())) {
                SleepConditionVariableSRW(&s.hold_wake, &s.jobs_lock,
                                          s.holding.load(std::memory_order_relaxed) ? 20 : INFINITE, 0);
            }
            if (!s.translate_jobs.empty() || !s.jobs.empty()) { // the draws' (HoldForDraws)
                RunDrawJob(s);
                continue;
            }
            Prepared* const prepared = s.prepare_jobs.front();
            s.prepare_jobs.pop_front();
            ReleaseSRWLockExclusive(&s.jobs_lock);
            u8 queued = Prepared::kQueued;
            if (prepared->state.compare_exchange_strong(queued, Prepared::kRunning, std::memory_order_acq_rel)) {
                RunPrepared(s, *prepared);
            }
            continue;
        }
        while (s.foresee_jobs.empty() && s.translate_jobs.empty() && s.jobs.empty() && s.prepare_jobs.empty() &&
               s.premade_jobs.empty()) {
            SleepConditionVariableSRW(&s.jobs_wake, &s.jobs_lock, INFINITE, 0);
        }
        if (s.foresee_jobs.empty() && !s.translate_jobs.empty()) {
            RunDrawJob(s); // a program of a draw: its pipeline waits for it
            continue;
        }
        if (s.foresee_jobs.empty() && s.jobs.empty() && s.prepare_jobs.empty()) {
            // Nothing else: a graphics pipeline of the start's backlog (RunPremadeJob).
            const std::wstring path = std::move(s.premade_jobs.front());
            s.premade_jobs.pop_front();
            const bool last = s.premade_jobs.empty();
            ReleaseSRWLockExclusive(&s.jobs_lock);
            RunPremadeJob(s, path);
            if (last) {
                LOG_INFO(kLog, "graphics pipelines of earlier runs made at the start: %u of %u records",
                         s.premade_made.load(std::memory_order_relaxed),
                         s.premade_listed.load(std::memory_order_relaxed));
            }
            continue;
        }
        if (!s.foresee_jobs.empty() || s.jobs.empty()) {
            // A compute program the game is about to need, or, with nothing for the draws, one
            // of the start's backlog.
            std::deque<Prepared*>& from = !s.foresee_jobs.empty() ? s.foresee_jobs : s.prepare_jobs;
            Prepared* const prepared = from.front();
            from.pop_front();
            ReleaseSRWLockExclusive(&s.jobs_lock);
            u8 queued = Prepared::kQueued;
            if (prepared->state.compare_exchange_strong(queued, Prepared::kRunning, std::memory_order_acq_rel)) {
                RunPrepared(s, *prepared);
            }
            continue;
        }
        RunDrawJob(s);
    }
}

void StartHelpers(State& s) {
    if (s.helpers != 0) {
        return;
    }
    SYSTEM_INFO system;
    GetSystemInfo(&system);
    const u32 half = system.dwNumberOfProcessors / 2;
    s.helpers = half < 1 ? 1 : half > 8 ? 8 : half; // the game's own threads need the rest
    for (u32 i = 0; i < s.helpers; ++i) {
        const HANDLE thread = CreateThread(nullptr, 0, &PipelineHelper, nullptr, 0, nullptr);
        if (thread != nullptr) {
            SetThreadPriority(thread, THREAD_PRIORITY_BELOW_NORMAL);
            CloseHandle(thread);
        }
    }
    // While the game is held for its programs (HoldForPrograms) the rest of the processors help too.
    const u32 extra = system.dwNumberOfProcessors > s.helpers + 2 ? system.dwNumberOfProcessors - s.helpers - 2 : 0;
    for (u32 i = 0; i < extra && i < 16; ++i) {
        const HANDLE thread = CreateThread(nullptr, 0, &PipelineHelper, &s.holding, 0, nullptr);
        if (thread != nullptr) {
            CloseHandle(thread);
        }
    }
    LOG_INFO(kLog, "%u helper threads make the pipelines", s.helpers);
}

void QueuePipeline(State& s, Job job) {
    StartHelpers(s);
    s.draw_jobs_queued.fetch_add(1, std::memory_order_release);
    AcquireSRWLockExclusive(&s.jobs_lock);
    s.jobs.push_back(job);
    ReleaseSRWLockExclusive(&s.jobs_lock);
    WakeConditionVariable(&s.jobs_wake);
}

// Whether vertex and pixel programs are translated by the helpers (gpu_translate_ahead). Not
// with translator_check or shader_dump, which need each translation where the draw asks for it.
bool TranslateAhead() {
    return Config::Get().gpu_translate_ahead && !Config::Get().translator_check && !Config::Get().shader_dump;
}

void QueueTranslation(State& s, std::function<void()> translate) {
    StartHelpers(s);
    s.draw_jobs_queued.fetch_add(1, std::memory_order_release);
    AcquireSRWLockExclusive(&s.jobs_lock);
    s.translate_jobs.push_back(std::move(translate));
    ReleaseSRWLockExclusive(&s.jobs_lock);
    WakeConditionVariable(&s.jobs_wake);
}

// The cache of compute programs (Prepared): every record kept by earlier runs goes to the
// helper threads, the oldest first (the programs the game runs early were kept early). Called
// once the translator's settings are final, when the card gets the game's memory: with
// shader_dump every program is translated where the game asks for it, so that it is dumped.
Gcn::ComputeSetup ComputeSetupOf(const u32* sh, const ComputeProgram& program);

// The compute programs of the game's own files become records of the cache, once: the packs
// hold every program's code and the registers of its dispatches (gpu/shader_packs.h), which is
// all the translation of a program that reads no texture depends on. From then on the start's
// preparation makes them all before the game loads a scene, so that no effect has to wait for
// its program the first time it shows. Which kind of texture a program gets is only known at the
// dispatch; the record of one that reads textures is a guess, every texture two-dimensional
// with float results, which is what all but two of the fifteen such programs the tunnel and the
// dock dispatch get (the lighting's and one with a one-dimensional table: those two are made at
// their first dispatch, as before, and kept from then on). A marker in the cache's folder says
// for which game folders (and which setting a record holds) this was done.
// True when the cache holds the packs' programs.
//
// Tunnel, combat with every attack, nothing kept by the driver (18/11/2026): the packs are read
// in 21 s and their 8049 programs made in 118 s, at the first start only (a second: 1.0 s);
// after that the only pipelines the game waited for were the lighting's four variants and the
// one-dimensional table's, in the scene's first four seconds, and none in the 260 s that followed.
bool KeepPackProgramsNow() {
    const Config::Settings& config = Config::Get();
    if (!config.gpu_pack_programs || config.game_base_dir.empty()) {
        return false;
    }
    const std::wstring folder = CacheFolder();
    std::error_code ignored;
    std::filesystem::create_directories(folder, ignored);
    const std::wstring marker = folder + L"\\packs.txt";
    const std::wstring want = std::wstring(L"packs 1, votes ") + (config.gpu_wave_votes ? L"1" : L"0") + L"\n" +
                              config.game_base_dir + L"\n" + config.game_patch_dir + L"\n";
    std::wstring have;
    if (const HANDLE file = CreateFileW(marker.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                                        FILE_ATTRIBUTE_NORMAL, nullptr);
        file != INVALID_HANDLE_VALUE) {
        wchar_t text[2048] = {};
        DWORD read = 0;
        if (ReadFile(file, text, sizeof(text) - sizeof(wchar_t), &read, nullptr)) {
            have.assign(text, read / sizeof(wchar_t));
        }
        CloseHandle(file);
    }
    // The marker's last line: whether every pack was understood ("partial": some programs are not
    // in the cache, and the game's memory is looked through for them, as when no pack was read).
    if (have == want + L"complete\n" || have == want + L"partial\n") {
        return have == want + L"complete\n";
    }
    LOG_INFO(kLog, "reading the game's shader packs for its compute programs (once)");
    Host::Window::SetTitle(L"Second Son Native — reading the game's files (first time only)");
    std::set<u64> seen, kept_hashes;
    u32 written = 0, there = 0, with_textures = 0, not_read = 0, write_failed = 0;
    static u32 sh[kSpaceSize]; // the registers ComputeSetupOf reads, from a pack's header
    const Gpu::ShaderPacks::Totals totals = Gpu::ShaderPacks::Scan(
        config.game_base_dir, config.game_patch_dir,
        [&](const Gpu::ShaderPacks::ComputeProgram& program) {
            // The same program comes in many packs: each once.
            u64 key = program.hash;
            for (const u32 part : {program.bytes, program.resources1, program.resources2, program.threads[0],
                                   program.threads[1], program.threads[2]}) {
                key = (key ^ part) * 0x100000001B3ull;
            }
            if (!seen.insert(key).second) {
                return;
            }
            constexpr u64 kPlace = AddrSpace::kArenaBase; // any address: the code is read from the copy
            const Gcn::CodeImage image{kPlace, program.code, program.bytes};
            Gcn::SetCodeImage(&image);
            ComputeProgram analysed;
            analysed.info = Gcn::AnalyzeProgram(kPlace);
            Gcn::SetCodeImage(nullptr);
            if (!analysed.info.ok) {
                ++not_read;
                return;
            }
            sh[Pm4::kShComputeRsrc1] = program.resources1;
            sh[Pm4::kShComputeRsrc1 + 1] = program.resources2;
            for (u32 k = 0; k < 3; ++k) {
                sh[Pm4::kShComputeNumThreadX + k] = program.threads[k];
            }
            Gcn::ComputeSetup setup = ComputeSetupOf(sh, analysed);
            const size_t textures = analysed.info.resources.textures.size();
            if (textures > Gcn::kMaxProgramTextures) {
                ++not_read;
                return;
            }
            with_textures += textures != 0 ? 1 : 0;
            for (size_t i = 0; i < textures; ++i) {
                setup.texture_kind[i] = Gcn::kTexture2D;
            }
            const std::vector<u8> record = RecordOf(kPlace, setup, program.code, program.bytes);
            const u64 hash = RecordHash(record);
            if (!kept_hashes.insert(hash).second) {
                return;
            }
            wchar_t name[40];
            std::swprintf(name, std::size(name), L"\\%016llx.bin", hash);
            if (GetFileAttributesW((folder + name).c_str()) != INVALID_FILE_ATTRIBUTES) {
                ++there;
            } else {
                const bool kept = KeepRecord(hash, record);
                written += kept ? 1 : 0;
                write_failed += kept ? 0 : 1;
            }
        },
        [](u32 done, u32 packs) {
            wchar_t title[160];
            std::swprintf(title, std::size(title),
                          L"Second Son Native — reading the game's files: %u of %u (first time only)", done,
                          packs);
            Host::Window::SetTitle(title);
            std::swprintf(title, std::size(title), L"Reading the game's files: %u of %u packs (first time only)",
                          done, packs);
            Host::ProgressWindow::Set(title, packs != 0 ? static_cast<double>(done) / packs : -1.0);
        });
    LOG_INFO(kLog, "the game's shader packs: %u read (%llu MiB) in %.1f s, %u with compute programs (%u left alone: "
                   "headers and code do not pair up); %zu different programs, %u read textures (taken to be "
                   "two-dimensional), %u could not be read; %u records written to the cache, %u were there",
             totals.files, totals.bytes >> 20, totals.milliseconds / 1000.0, totals.with_programs, totals.refused,
             seen.size(), with_textures, not_read, written, there);
    for (const std::wstring& name : totals.refused_names) {
        LOG_WARN(kLog, "pack left alone: %ls", name.c_str());
    }
    // A record that could not be written leaves its program out of the cache: "partial" too
    // (Foresee and the look through the game's memory then stay on).
    if (write_failed != 0) {
        LOG_WARN(kLog, "%u records of the game's compute programs could not be written to the cache", write_failed);
    }
    const bool complete = totals.with_programs != 0 && totals.refused == 0 && write_failed == 0;
    if (totals.with_programs != 0) {
        if (const HANDLE file = CreateFileW(marker.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                                            FILE_ATTRIBUTE_NORMAL, nullptr);
            file != INVALID_HANDLE_VALUE) {
            const std::wstring text = want + (complete ? L"complete\n" : L"partial\n");
            DWORD done = 0;
            WriteFile(file, text.data(), static_cast<DWORD>(text.size() * sizeof(wchar_t)), &done, nullptr);
            CloseHandle(file);
        }
    }
    return complete;
}

// A census of the translator over the whole game (scan_packs with scan_translate): every compute,
// pixel and vertex program of the game's shader packs is handed to the translator here, with no
// card and no game running, and what it refuses is logged, program by program and summed by
// reason. The runs of the game only ever show the programs of the scenes played.
// Compute programs get the registers of their pack's header and two-dimensional textures; pixel
// programs a plain state (every attribute from the vertex parameter of the same number, 16-bit
// float colours to eight targets, two-dimensional textures); vertex programs none of the game's
// memory, so one that calls its fetch routine through a register stops there (the call's address
// reads as 0: "the program runs into unmapped memory at 0", counted apart): only what comes
// before the call is looked at.
//
// Version 1.07 of the game, 18/11/2026: 8049 compute programs, 6 refused (v_div_scale_f32 in 2,
// ds_write2_b64 in 1, s_addc_u32 in 1, and 2 with an operand numbered 249 that takes a second
// word: since 05/12/2026 known as the SDWA word of PS4 Pro programs, gcn_spirv.cpp EmitSdwa);
// 1986 pixel programs, 12 refused (ds_swizzle_b32 in
// 10, ds_append in 1, v_bfrev_b32 in 1); 339 vertex programs, 309 of them stop at the call of
// their fetch routine and the other 30 translate. 10374 programs in all, as counted on 16/11.
// The code of the refused ones goes to local\captures\refused-packs (tools/gcndis.py reads it).
void CheckPackProgramsNow() {
    const Config::Settings& config = Config::Get();
    struct Stage {
        const char* name;
        const char* letters;
        u32 programs = 0, refused = 0, stopped_at_call = 0, own_address = 0, fallback_flow = 0;
        u64 words = 0, instructions = 0;
    };
    Stage stages[3] = {{"compute", "cs"}, {"pixel", "ps"}, {"vertex", "vs"}};
    std::map<std::string, u32> reasons; // a refusal without its place, and how many programs
    std::map<u32, u32> other_kinds;
    std::set<u64> seen;
    static u32 sh[kSpaceSize];
    u32 dumped = 0;
    double ms = 0;
    constexpr u64 kPlace = AddrSpace::kArenaBase;
    const std::wstring folder = config.root_dir + L"\\local\\captures\\refused-packs";
    const auto note = [&](Stage& stage, u32 hash, const u8* code, u32 bytes, bool ok, const std::string& error,
                          const Gcn::Translation* translation) {
        ++stage.programs;
        if (ok) {
            if (translation != nullptr && (config.scan_dump_a == hash || config.scan_dump_b == hash) && hash != 0) {
                // scan_dump_a, scan_dump_b: the translation of these programs, for spirv-val.
                const std::wstring spirv_folder = config.root_dir + L"\\local\\captures\\spirv-packs";
                std::error_code ignored;
                std::filesystem::create_directories(spirv_folder, ignored);
                wchar_t name[64];
                std::swprintf(name, std::size(name), L"\\%hs_%08x_%u.spv", stage.letters, hash, bytes);
                const HANDLE file = CreateFileW((spirv_folder + name).c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                                                FILE_ATTRIBUTE_NORMAL, nullptr);
                if (file != INVALID_HANDLE_VALUE) {
                    DWORD written = 0;
                    WriteFile(file, translation->spirv.data(), static_cast<DWORD>(translation->spirv.size() * 4),
                              &written, nullptr);
                    CloseHandle(file);
                }
            }
            if (translation != nullptr) {
                stage.words += translation->spirv.size();
                stage.instructions += translation->instructions;
                stage.own_address += translation->uses_address ? 1 : 0;
                stage.fallback_flow += translation->flow_fallback.empty() ? 0 : 1;
            }
            return;
        }
        if (&stage == &stages[2] && (error.find("jump to an address computed at run time") != std::string::npos ||
                                     error.find("runs into unmapped memory at 0") != std::string::npos)) {
            ++stage.stopped_at_call;
            return;
        }
        ++stage.refused;
        // The reason without the place: "... (instruction 0x12345678 at 0x1000000abc)".
        std::string reason = error;
        const size_t at = reason.find(" at 0x");
        if (at != std::string::npos) {
            const size_t close = reason.find(')', at);
            reason.erase(at, close == std::string::npos ? std::string::npos : close - at);
        }
        ++reasons[std::string(stage.name) + ": " + reason];
        LOG_WARN(kLog, "pack census: %s program %08X (%u bytes) is refused: %s", stage.name, hash, bytes,
                 error.c_str());
        if (dumped < 400) {
            ++dumped;
            std::error_code ignored;
            std::filesystem::create_directories(folder, ignored);
            wchar_t name[64];
            std::swprintf(name, std::size(name), L"\\%hs_%08x_%u.bin", stage.letters, hash, bytes);
            const HANDLE file = CreateFileW((folder + name).c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                                            FILE_ATTRIBUTE_NORMAL, nullptr);
            if (file != INVALID_HANDLE_VALUE) {
                DWORD written = 0;
                WriteFile(file, code, bytes, &written, nullptr);
                CloseHandle(file);
            }
        }
    };
    const auto timed = [&ms](const auto& work) {
        LARGE_INTEGER start, end, frequency;
        QueryPerformanceCounter(&start);
        work();
        QueryPerformanceCounter(&end);
        QueryPerformanceFrequency(&frequency);
        ms += static_cast<double>(end.QuadPart - start.QuadPart) * 1000.0 / static_cast<double>(frequency.QuadPart);
    };
    const Gpu::ShaderPacks::Totals totals = Gpu::ShaderPacks::Scan(
        config.game_base_dir, config.game_patch_dir,
        [&](const Gpu::ShaderPacks::ComputeProgram& program) {
            u64 key = program.hash;
            for (const u32 part : {program.bytes, program.resources2, program.threads[0], program.threads[1],
                                   program.threads[2]}) {
                key = (key ^ part) * 0x100000001B3ull;
            }
            if (!seen.insert(key).second) {
                return;
            }
            timed([&] {
                const Gcn::CodeImage image{kPlace, program.code, program.bytes};
                Gcn::SetCodeImage(&image);
                ComputeProgram analysed;
                analysed.info = Gcn::AnalyzeProgram(kPlace);
                if (!analysed.info.ok || analysed.info.resources.textures.size() > Gcn::kMaxProgramTextures) {
                    note(stages[0], program.hash, program.code, program.bytes, false,
                         analysed.info.ok ? "more textures than a program can have here" : analysed.info.error, nullptr);
                } else {
                    sh[Pm4::kShComputeRsrc1] = program.resources1;
                    sh[Pm4::kShComputeRsrc1 + 1] = program.resources2;
                    for (u32 k = 0; k < 3; ++k) {
                        sh[Pm4::kShComputeNumThreadX + k] = program.threads[k];
                    }
                    Gcn::ComputeSetup setup = ComputeSetupOf(sh, analysed);
                    for (size_t i = 0; i < analysed.info.resources.textures.size(); ++i) {
                        setup.texture_kind[i] = Gcn::kTexture2D;
                    }
                    const Gcn::Translation translation = Gcn::TranslateComputeProgram(kPlace, setup);
                    note(stages[0], program.hash, program.code, program.bytes, translation.ok, translation.error,
                         &translation);
                }
                Gcn::SetCodeImage(nullptr);
            });
        },
        {},
        [&](const Gpu::ShaderPacks::OtherProgram& program) {
            if (program.kind > 1) {
                ++other_kinds[program.kind];
                return;
            }
            if (!seen.insert((static_cast<u64>(program.hash) << 32 | program.bytes) ^ (program.kind + 1) * 0x9E3779B97F4A7C15ull)
                     .second) {
                return;
            }
            timed([&] {
                const Gcn::CodeImage image{kPlace, program.code, program.bytes};
                Gcn::SetCodeImage(&image);
                if (program.kind == 0) {
                    const Gcn::ProgramInfo info = Gcn::AnalyzeProgram(kPlace);
                    if (!info.ok || info.resources.textures.size() > Gcn::kMaxProgramTextures) {
                        note(stages[1], program.hash, program.code, program.bytes, false,
                             info.ok ? "more textures than a program can have here" : info.error, nullptr);
                    } else {
                        Gcn::PixelSetup setup{};
                        for (u32 n = 0; n < 32; ++n) {
                            setup.input_control[n] = n;
                        }
                        setup.input_layout = 0x2;           // perspective weights at the pixel's centre
                        setup.export_formats = 0x44444444;  // 16-bit float, four components, every target
                        setup.targets = 0xFF;
                        setup.linear_attributes = 1;
                        setup.whole_attributes = 1;
                        if (config.pixel_stores && info.hash == kBokehPixel) {
                            setup.targets = 0;
                            setup.input_layout = 0x301;
                            setup.pixel_stores = true;
                        }
                        for (size_t i = 0; i < info.resources.textures.size(); ++i) {
                            setup.texture_kind[i] = Gcn::kTexture2D;
                        }
                        const Gcn::Translation translation = Gcn::TranslatePixelProgram(kPlace, setup);
                        note(stages[1], program.hash, program.code, program.bytes, translation.ok, translation.error,
                             &translation);
                    }
                } else {
                    static const u32 kNoUserData[16] = {};
                    const Gcn::Translation translation = Gcn::TranslateVertexProgram(kPlace, kNoUserData, false);
                    note(stages[2], program.hash, program.code, program.bytes, translation.ok, translation.error,
                         &translation);
                }
                Gcn::SetCodeImage(nullptr);
            });
        });
    LOG_INFO(kLog, "pack census: %u packs read (%llu MiB); %.1f s of translation", totals.files, totals.bytes >> 20,
             ms / 1000.0);
    for (const Stage& stage : stages) {
        LOG_INFO(kLog, "pack census: %s programs: %u different ones, %u refused%s; translated: %llu words of SPIR-V "
                       "from %llu instructions, %u read their own address, %u with their flow as one switch in a loop",
                 stage.name, stage.programs, stage.refused,
                 &stage == &stages[2]
                     ? (", " + std::to_string(stage.stopped_at_call) +
                        " stop at the call of their fetch routine (not a refusal: its address comes from the game)")
                           .c_str()
                     : "",
                 stage.words, stage.instructions, stage.own_address, stage.fallback_flow);
    }
    for (const auto& [kind, count] : other_kinds) {
        LOG_INFO(kLog, "pack census: %u programs of stage kind %u (geometry or tessellation: not looked at)", count,
                 kind);
    }
    std::vector<std::pair<u32, std::string>> sorted;
    for (const auto& [reason, count] : reasons) {
        sorted.push_back({count, reason});
    }
    std::sort(sorted.begin(), sorted.end(), std::greater<>());
    for (size_t i = 0; i < sorted.size() && i < 60; ++i) {
        LOG_INFO(kLog, "pack census: %5u programs: %s", sorted[i].first, sorted[i].second.c_str());
    }
    if (sorted.size() > 60) {
        LOG_INFO(kLog, "pack census: and %zu more reasons", sorted.size() - 60);
    }
}

void StartTranslationPreload();
bool PrepareOn();
void OpenDriverCache(State& s);
std::vector<std::vector<u8>> LoadListed(State& s);
void PrepareAtStart(State& s, const std::vector<Prepared*>& compute, const std::vector<std::vector<u8>>& recipes);

void StartPrepare(State& s) {
    StartTranslationPreload(); // gpu_translation_preload: before any draw asks for a kept translation
    if (!Config::Get().gpu_shader_cache || Config::Get().shader_dump) {
        return;
    }
    OpenDriverCache(s);                                   // for every pipeline made from here on
    const std::vector<std::vector<u8>> recipes = LoadListed(s); // the lists of pipelines
    const bool at_start = PrepareOn();
    if (at_start) {
        // gpu_prepare_at_start: everything below is made now, before the game's first frame, in
        // the open (the window's title is hidden in fullscreen).
        Host::ProgressWindow::Open(L"Second Son Native");
        Host::ProgressWindow::Set(L"Preparing the game's visual effects...", -1.0);
    } else {
        // The graphics pipelines kept by earlier runs, the newest first (the scenes played last),
        // behind every other job of the helpers (RunPremadeJob). With gpu_prepare_at_start the
        // lists of pipelines take their place.
        std::vector<std::pair<std::filesystem::file_time_type, std::wstring>> records;
        std::error_code error;
        for (const auto& entry : std::filesystem::directory_iterator(GraphicsFolder(), error)) {
            const std::filesystem::path& path = entry.path();
            if (entry.is_regular_file(error) && path.extension() == L".bin" && path.stem().native().size() == 16) {
                records.emplace_back(entry.last_write_time(error), path.native());
            }
        }
        std::sort(records.begin(), records.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
        if (!records.empty()) {
            s.premade_listed.store(static_cast<u32>(records.size()), std::memory_order_relaxed);
            StartHelpers(s);
            AcquireSRWLockExclusive(&s.jobs_lock);
            for (auto& [time, path] : records) {
                s.premade_jobs.push_back(std::move(path));
            }
            ReleaseSRWLockExclusive(&s.jobs_lock);
            WakeAllConditionVariable(&s.jobs_wake);
            LOG_INFO(kLog, "the helper threads make the %zu graphics pipelines kept by earlier runs (local\\cache\\%ls\\"
                           "graphics), behind everything else",
                     records.size(), Config::Get().gpu_cache_name.c_str());
        }
    }
    s.packs_ready = KeepPackProgramsNow();
    std::vector<std::pair<std::filesystem::file_time_type, std::filesystem::path>> files;
    std::error_code error;
    for (const auto& entry : std::filesystem::directory_iterator(CacheFolder(), error)) {
        const std::filesystem::path& path = entry.path();
        if (entry.is_regular_file(error) && path.extension() == L".bin" && path.stem().native().size() == 16) {
            files.emplace_back(entry.last_write_time(error), path);
        }
    }
    std::sort(files.begin(), files.end());
    std::vector<Prepared*> queued;
    for (const auto& [time, path] : files) {
        const std::wstring stem = path.stem().native();
        wchar_t* end = nullptr;
        const u64 hash = std::wcstoull(stem.c_str(), &end, 16);
        if (end != stem.c_str() + stem.size()) {
            continue;
        }
        auto p = std::make_unique<Prepared>();
        p->hash = hash;
        p->file = path.native();
        p->scanned = true; // counted by the wait at the end of a frame (HoldForPrograms)
        const auto [at, added] = s.prepared.emplace(hash, std::move(p));
        if (added) {
            queued.push_back(at->second.get());
        }
    }
    s.prepared_listed = static_cast<u32>(queued.size());
    s.scan_queued += static_cast<u32>(queued.size());
    if (at_start) {
        PrepareAtStart(s, queued, recipes);
        return;
    }
    if (queued.empty()) {
        return;
    }
    StartHelpers(s);
    AcquireSRWLockExclusive(&s.jobs_lock);
    s.prepare_jobs.insert(s.prepare_jobs.end(), queued.begin(), queued.end());
    ReleaseSRWLockExclusive(&s.jobs_lock);
    WakeAllConditionVariable(&s.jobs_wake);
    LOG_INFO(kLog, "the helper threads prepare the %zu compute programs of the cache (local\\cache\\%ls: those of "
                   "the game's files and those kept by earlier runs)%s",
             s.prepared.size(), Config::Get().gpu_cache_name.c_str(),
             s.packs_ready ? "" : "; the game's files were not read: its memory is looked through for more");
}

void DumpShader(const char* stage, u64 program, u64 variant, const std::vector<u32>& words) {
    const std::wstring folder = Config::Get().root_dir + L"\\local\\captures\\spirv";
    std::error_code ignored;
    std::filesystem::create_directories(folder, ignored);
    wchar_t name[96];
    std::swprintf(name, std::size(name), L"\\%hs_%llx_%llx.spv", stage, program, variant);
    const HANDLE file = CreateFileW((folder + name).c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                                    FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file != INVALID_HANDLE_VALUE) {
        DWORD written = 0;
        WriteFile(file, words.data(), static_cast<DWORD>(words.size() * sizeof(u32)), &written, nullptr);
        CloseHandle(file);
    }
}

// The machine code of a program, kept for study (with shader_dump): the code and its 28-byte
// description (CodeBytes), as tools/gcndis.py reads them, in local/captures/<folder>.
void DumpCode(const char* folder_name, const char* stage, u64 program, const char* suffix = "", bool always = false) {
    if (!always && !Config::Get().shader_dump) {
        return;
    }
    const u32 bytes = CodeBytes(program);
    if (bytes == 0) {
        return;
    }
    wchar_t sub[64];
    std::swprintf(sub, std::size(sub), L"\\local\\captures\\%hs", folder_name);
    const std::wstring folder = Config::Get().root_dir + sub;
    std::error_code ignored;
    std::filesystem::create_directories(folder, ignored);
    wchar_t name[96];
    std::swprintf(name, std::size(name), L"\\%hs_%llx%hs.bin", stage, program, suffix);
    const HANDLE file = CreateFileW((folder + name).c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                                    FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file != INVALID_HANDLE_VALUE) {
        DWORD written = 0;
        WriteFile(file, reinterpret_cast<const void*>(program), bytes, &written, nullptr);
        CloseHandle(file);
    }
}

// A program the translator refused, or handles only in part.
void DumpRefused(const char* stage, u64 program) { DumpCode("refused", stage, program); }

struct DrawCall {
    u64 program;
    const u32* user_data;
    u64 index_address; // 0 = no index buffer
    u32 index_count;
    u32 index_bytes;
    s32 index_offset;
};

Gcn::Translation TranslateVertexFromCode(const PipelineList::VertexPart& part, const u8* code, const u8* fetch_code,
                                         bool capture, const std::vector<Gcn::BufferWords>* known, const u8* kinds) {
    u32 data[16] = {};
    const Gcn::CodeImage fetch{part.routine_address, fetch_code, 4ull * part.routine_words};
    const Gcn::CodeImage image{part.address, code, part.bytes, fetch_code != nullptr ? &fetch : nullptr};
    if (fetch_code != nullptr) {
        data[part.call_register] = static_cast<u32>(fetch.address);
        data[part.call_register + 1] = static_cast<u32>(fetch.address >> 32);
    }
    Gcn::SetCodeImage(&image);
    Gcn::Translation translated = Gcn::TranslateVertexProgram(part.address, data, capture, known, kinds);
    Gcn::SetCodeImage(nullptr);
    return translated;
}

// Runs the first vertices of `draw` through the translated program on the card and through the
// interpreter on the CPU, and compares the positions.
// False when the program was not compared because its inputs on the card differed from the game's
// pages (the caller tries again later); true in every other case.
bool CompareWithInterpreter(State& s, const DrawCall& draw, bool z_minus_w_to_w,
                            const std::vector<Gcn::BufferWords>* known_buffers,
                            const PipelineList::VertexPart* inputs, const VertexVariant* first_try) {
    if (s.capture == VK_NULL_HANDLE) {
        return true;
    }
    const s32 call = inputs != nullptr ? inputs->call_register : -1;
    const u64 fetch = call >= 0 ? draw.user_data[call] | (static_cast<u64>(draw.user_data[call + 1]) << 32) : 0;
    const Gcn::Translation translation =
        inputs != nullptr ? TranslateVertexFromCode(*inputs, reinterpret_cast<const u8*>(draw.program),
                                                    reinterpret_cast<const u8*>(fetch), true, known_buffers, nullptr)
                          : Gcn::TranslateVertexProgram(draw.program, draw.user_data, true, known_buffers);
    if (!translation.ok) {
        return true;
    }
    VertexVariant variant;
    variant.spirv = translation.spirv;
    PipelineKey key;
    key.vertex = &variant;
    key.z_minus_w_to_w = z_minus_w_to_w;
    key.capture = true;
    const VkPipeline pipeline = MakePipeline(s, key);
    if (pipeline == VK_NULL_HANDLE) {
        return true;
    }
    const u32 count = (draw.index_count < kCheckVertices ? draw.index_count : kCheckVertices) / 3 * 3;
    Gcn::ShaderConstants constants{};
    std::memcpy(constants.vertex_user_data, draw.user_data, sizeof(constants.vertex_user_data));
    constants.memory_base = static_cast<u32>(s.memory_base);
    constants.memory_last_word = static_cast<u32>(s.memory_size / 4 - 1);
    const bool was_recording = s.recording;
    Flush(s); // the capture uses the queue: what was recorded goes first
    // With gpu_touch_analysed a draw's reads are asked about once both its programs are known, after
    // this (DrawOne); the capture runs now, so the vertex program's are asked about here.
    if (Config::Get().gpu_touch_analysed) {
        AskProgram(s, s.vertex_resources, draw.user_data, kSideReal);
    }
    if (SyncMemory(s, s.sync) != 0) { // and it reads the card's copy of the game's memory
        SubmitAndWait(s, s.sync, nullptr);
        s.stage_used = StageBase(s);
    }

    // Record the input words the interpreter actually uses, including the indices the draw reads.
    Gcn::ComputeMemory memory;
    memory.low = s.memory_base;
    memory.high = s.memory_base + s.memory_size;
    memory.most_pages = kCheckInputBytes / 4096;
    float expected[kCheckVertices][4];
    Gcn::RunStatus status = Gcn::RunStatus::Ok;
    for (u32 i = 0; i < count; ++i) {
        u32 index = i;
        if (draw.index_address != 0) {
            index = 0;
            status = Gcn::ReadComputeMemory(memory, draw.index_address + u64{i} * draw.index_bytes,
                                            &index, draw.index_bytes);
            if (status != Gcn::RunStatus::Ok) {
                break;
            }
        }
        status = Gcn::RunVertexProgram(draw.program, draw.user_data, index + static_cast<u32>(draw.index_offset),
                                       0, expected[i], nullptr, nullptr, &memory).status;
        if (status != Gcn::RunStatus::Ok) {
            break;
        }
    }

    std::vector<VkBufferCopy> input_copies;
    u64 input_bytes = 0;
    for (const auto& [address, page] : memory.pages) {
        const u64 from = std::max(address, memory.low) - memory.low;
        const u64 to = std::min(address + 4096, memory.high) - memory.low;
        if (!input_copies.empty() && input_copies.back().srcOffset + input_copies.back().size == from) {
            input_copies.back().size += to - from;
        } else {
            input_copies.push_back(VkBufferCopy{from, input_bytes, to - from});
        }
        input_bytes += to - from;
    }

    VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    Vk::vkResetCommandBuffer(s.side, 0);
    Vk::vkBeginCommandBuffer(s.side, &begin);
    if (!input_copies.empty()) {
        VkMemoryBarrier barrier{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        barrier.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
        barrier.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
        Vk::vkCmdPipelineBarrier(s.side, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                                 0, 1, &barrier, 0, nullptr, 0, nullptr);
        // The copy and the capture see the same buffer contents in the same submission.
        Vk::vkCmdCopyBuffer(s.side, s.memory, s.vertex_check_buffer, static_cast<u32>(input_copies.size()),
                            input_copies.data());
        barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        barrier.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
        Vk::vkCmdPipelineBarrier(s.side, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT,
                                 0, 1, &barrier, 0, nullptr, 0, nullptr);
    }
    VkRenderingInfo rendering{VK_STRUCTURE_TYPE_RENDERING_INFO};
    rendering.renderArea = VkRect2D{{0, 0}, {1, 1}};
    rendering.layerCount = 1;
    Vk::vkCmdBeginRendering(s.side, &rendering);
    Vk::vkCmdBindPipeline(s.side, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
    if (s.g->feedback_loop) {
        Vk::vkCmdSetAttachmentFeedbackLoopEnableEXT(s.side, VK_IMAGE_ASPECT_NONE);
    }
    Vk::vkCmdBindDescriptorSets(s.side, VK_PIPELINE_BIND_POINT_GRAPHICS, s.layout, 0, 1, &s.memory_set,
                                0, nullptr);
    Vk::vkCmdPushConstants(s.side, s.layout, kAllStages, 0,
                           sizeof(constants), &constants);
    const VkDeviceSize zero = 0;
    Vk::vkCmdBindTransformFeedbackBuffersEXT(s.side, 0, 1, &s.capture, &zero, nullptr);
    Vk::vkCmdBeginTransformFeedbackEXT(s.side, 0, 0, nullptr, nullptr);
    if (draw.index_address != 0) {
        Vk::vkCmdBindIndexBuffer(s.side, s.memory, draw.index_address - s.memory_base,
                                 draw.index_bytes == 4 ? VK_INDEX_TYPE_UINT32 : VK_INDEX_TYPE_UINT16);
        Vk::vkCmdDrawIndexed(s.side, count, 1, 0, draw.index_offset, 0);
    } else {
        Vk::vkCmdDraw(s.side, count, 1, static_cast<u32>(draw.index_offset), 0);
    }
    Vk::vkCmdEndTransformFeedbackEXT(s.side, 0, 0, nullptr, nullptr);
    Vk::vkCmdEndRendering(s.side);
    Vk::vkEndCommandBuffer(s.side);
    const bool ran = SubmitAndWait(s, s.side, nullptr);
    Vk::vkDestroyPipeline(s.g->device, pipeline, nullptr);
    if (was_recording && !s.broken) {
        BeginRecording(s);
    }
    if (!ran) {
        return true;
    }

    // Only the words used by the interpreter matter. A stale index can change the whole set of
    // shader reads, so test the input words before interpreting any difference in the positions.
    const u32* card = s.vertex_check_data;
    for (const auto& [address, page] : memory.pages) {
        const u64 from = std::max(address, memory.low);
        const u64 to = std::min(address + 4096, memory.high);
        const u32 first = static_cast<u32>((from - address) / 4);
        const size_t words = (to - from) / 4;
        std::span<const u32> card_words{card, words};
        size_t difference = page->FirstDifferentWord(card_words, first);
        std::array<u32, 1024> stale;
        bool injected = false;
        if (difference == words && first_try != nullptr && Config::Get().translator_check_stale_once &&
            s.vertex_check_stale_variant == nullptr && status == Gcn::RunStatus::Ok && count != 0) {
            for (size_t i = 0; i < words; ++i) {
                const size_t index = first + i;
                if ((page->read[index / 64] & (1ull << (index % 64))) == 0) {
                    continue;
                }
                // Change only the comparison copy. The game and GPU keep their real inputs.
                std::copy_n(card, words, stale.data());
                stale[i] ^= 1;
                card_words = {stale.data(), words};
                difference = page->FirstDifferentWord(card_words, first);
                s.vertex_check_stale_variant = first_try;
                s.vertex_check_stale_program = draw.program;
                injected = true;
                LOG_INFO(kLog, "translator check test: injected one stale input for program %#llx on frame %llu",
                         draw.program, s.frame);
                break;
            }
        }
        if (difference != words) {
            s.vertex_inputs_differed += injected ? 0 : 1; // the test's own mismatch is not a finding
            LOG_WARN(kLog, "translator check: program %#llx not compared: different inputs on the card "
                           "(at %#llx: pages %08x, card %08x)",
                     draw.program, from + 4 * difference, page->words[first + difference], card_words[difference]);
            return false;
        }
        card += words;
    }
    if (status != Gcn::RunStatus::Ok) {
        LOG_WARN(kLog, "translator check: the interpreter cannot run the program at %#llx (%s)",
                 draw.program, Gcn::StatusName(status));
        return true;
    }

    double worst = 0;
    u32 worst_vertex = 0;
    for (u32 i = 0; i < count; ++i) {
        const float* got = s.capture_data + 4ull * i;
        double size = 1.0;
        for (u32 k = 0; k < 4; ++k) {
            const double magnitude = std::fabs(static_cast<double>(expected[i][k]));
            size = magnitude > size ? magnitude : size;
        }
        for (u32 k = 0; k < 4; ++k) {
            const bool both_nan = std::isnan(expected[i][k]) && std::isnan(got[k]);
            const double difference =
                both_nan ? 0.0 : std::fabs(static_cast<double>(expected[i][k]) - got[k]) / size;
            if (!(difference <= worst)) { // also catches a NaN on one side only
                worst = std::isnan(difference) ? 1.0e30 : difference;
                worst_vertex = i;
            }
        }
    }
    ++s.checked;
    s.checked_vertices += count;
    const bool agrees = worst < 1.0e-3;
    s.agreed += agrees ? 1 : 0;
    s.worst = worst > s.worst ? worst : s.worst;
    if (!agrees) {
        const float* got = s.capture_data + 4ull * worst_vertex;
        LOG_WARN(kLog, "translator check: program %#llx differs from the interpreter by %.3g of the "
                       "position's size at vertex %u (card: %g %g %g %g)",
                 draw.program, worst, worst_vertex, got[0], got[1], got[2], got[3]);
    }
    return true;
}

double MillisecondsSince(const LARGE_INTEGER& start) {
    LARGE_INTEGER frequency, now;
    QueryPerformanceFrequency(&frequency);
    QueryPerformanceCounter(&now);
    return static_cast<double>(now.QuadPart - start.QuadPart) * 1000.0 /
           static_cast<double>(frequency.QuadPart);
}

u64 Mix(u64 hash, u64 value);

// The stride and format words of the buffers a vertex program reads through (resources.read_buffers),
// as the draw's registers and the game's memory hold them now. False when one of them cannot be
// reached inside the memory the card sees.
bool BufferWordsOf(const State& s, const Gcn::ProgramResources& resources, const u32* user_data,
                   std::vector<Gcn::BufferWords>* out) {
    const auto inside = [&s](u64 address, u64 bytes) {
        return address >= s.memory_base && address + bytes <= s.memory_base + s.memory_size;
    };
    // Where a load's words are: the address its pointer holds, plus its offset.
    const auto place = [&](const auto& self, s16 index, u64* address) -> bool {
        const Gcn::ProgramResources::Load& load = resources.loads[index];
        u32 pointer[2];
        if (load.parent < 0) {
            if (load.word + 2u > 16) {
                return false;
            }
            pointer[0] = user_data[load.word];
            pointer[1] = user_data[load.word + 1];
        } else {
            u64 parent = 0;
            if (!self(self, load.parent, &parent) || load.word + 2u > resources.loads[load.parent].words ||
                !inside(parent + 4ull * load.word, 8)) {
                return false;
            }
            std::memcpy(pointer, reinterpret_cast<const void*>(parent + 4ull * load.word), 8);
        }
        *address = ((pointer[0] | (static_cast<u64>(pointer[1]) << 32)) & 0xFFFFFFFFFFFCull) + load.offset;
        return true;
    };
    out->clear();
    for (const Gcn::ProgramResources::Ref& ref : resources.read_buffers) {
        u32 words[4];
        if (ref.load < 0) {
            if (ref.word + 4u > 16) {
                return false;
            }
            std::memcpy(words, user_data + ref.word, 16);
        } else {
            u64 address = 0;
            if (!place(place, ref.load, &address) || ref.word + 4u > resources.loads[ref.load].words ||
                !inside(address + 4ull * ref.word, 16)) {
                return false;
            }
            std::memcpy(words, reinterpret_cast<const void*>(address + 4ull * ref.word), 16);
        }
        out->push_back(Gcn::BufferWords{words[1] & 0x3FFF0000u, words[3]});
    }
    return true;
}

// The translation of the vertex program a draw uses, or null. A translation is made for one
// fetch subroutine and one set of strides and formats of the buffers the program reads through.
// ---- Translations of vertex programs kept between runs (as for pixel programs, further down) ----
// A vertex translation depends on the program's code, on the code of the fetch routine it calls
// (up to that routine's return, s_setpc_b64), on the buffers' formats it was given and on the
// translator: the record's name hashes all of them with TranslatorStamp and gpu_spirv_salt.
// local\cache\<name>\translations\vs_<hash>.bin:
//   0 "SSNV", version   8 parameters   12 call register   16 flow-fallback bytes   20 SPIR-V words
//   24: the text, then the SPIR-V
constexpr u32 kVertexTranslationMagic = 0x564E5353; // "SSNV"
constexpr size_t kVertexTranslationHeader = 24;
u64 TranslatorStamp();

u64 VertexTranslationKeyOf(const PipelineList::VertexPart& part) {
    u64 hash = Mix(Mix(0xCBF29CE484222325ull ^ 0x56, TranslatorStamp()), Config::Get().gpu_spirv_salt);
    for (const u64 word : {part.code, u64{part.bytes}, part.address, part.routine_code, u64{part.routine_words},
                           part.routine_address, static_cast<u64>(part.call_register)}) {
        hash = Mix(hash, word);
    }
    hash = Mix(hash, part.formats_known ? part.buffers.size() : ~0ull);
    for (const u32 word : part.buffers) {
        hash = Mix(hash, word);
    }
    hash = Mix(hash, part.kinds.size());
    for (const u8 kind : part.kinds) {
        hash = Mix(hash, kind);
    }
    return hash != 0 ? hash : 1;
}

// The words of the fetch routine at `subroutine`, up to and with its s_setpc_b64 (the routine
// returns); false when no end is found in its first 1024 words.
bool RoutineWords(u64 subroutine, std::vector<u32>* out) {
    const auto readable = [](u64 address) {
        Kernel::Memory::Mapping mapping;
        return Kernel::Memory::Find(address, &mapping) && !mapping.reserved_only && address + 4 <= mapping.address + mapping.size;
    };
    out->clear();
    for (u32 n = 0; n < 1024 && readable(subroutine + 4ull * n); ++n) {
        const u32 word = reinterpret_cast<const u32*>(subroutine)[n];
        out->push_back(word);
        if ((word & 0xFF80FF00u) == 0xBE802000u) { // s_setpc_b64: the routine returns
            return true;
        }
    }
    return false;
}

// Stable addresses reserved for copies of position-independent code. They are below the
// guest image, runtime and memory arenas. SSNP v1 can read and reconstruct these recipes.
constexpr u64 kProgramCopyAddress = 0x100000000ull, kFetchCopyAddress = 0x200000000ull;

bool NormalizeVertexPart(State& s, PipelineList::VertexPart& part, const u8* code, const u8* routine) {
    const u64 routine_bytes = 4ull * part.routine_words;
    const bool fetch = part.routine_address != 0;
    if (fetch && (part.routine_words == 0 || part.routine_address == part.address ||
                  (part.routine_address > part.address ? part.routine_address - part.address < part.bytes
                                                       : part.address - part.routine_address < routine_bytes))) {
        return false;
    }
    const std::array<u64, 5> identity = {part.code, part.bytes, part.routine_code, part.routine_words,
                                         static_cast<u64>(part.call_register)};
    auto [at, fresh] = s.vertex_code_use.try_emplace(identity);
    if (fresh) {
        const Gcn::CodeImage fetch_image{part.routine_address, routine, routine_bytes};
        const Gcn::CodeImage image{part.address, code, part.bytes, fetch ? &fetch_image : nullptr};
        at->second = Gcn::InspectGraphicsCode(image, part.call_register);
    }
    const Gcn::GraphicsCodeUse use = at->second;
    if (!use.bounded) {
        s.vertex_code_use.erase(at);
        return false;
    }
    if (!use.program_address) {
        part.address = kProgramCopyAddress;
    }
    if (fetch && !use.routine_address) {
        part.routine_address = kFetchCopyAddress;
    }
    return true;
}

bool NormalizePixelPart(State& s, PipelineList::PixelPart& part, const u8* code) {
    auto [at, fresh] = s.pixel_code_use.try_emplace(std::pair{part.code, part.bytes});
    if (fresh) {
        at->second = Gcn::InspectGraphicsCode(Gcn::CodeImage{part.address, code, part.bytes}, -1);
    }
    const Gcn::GraphicsCodeUse use = at->second;
    if (!use.bounded) {
        s.pixel_code_use.erase(at);
        return false;
    }
    if (!use.program_address) {
        part.address = kProgramCopyAddress;
    }
    return true;
}

std::wstring VertexTranslationPath(u64 key) {
    wchar_t name[48];
    std::swprintf(name, std::size(name), L"\\translations\\vs_%016llx.bin", static_cast<unsigned long long>(key));
    return CacheFolder() + name;
}

std::wstring TranslationPath(u64 key);

// gpu_translation_preload: the kept translations (of vertex and pixel programs) this translator
// version used in earlier runs are read into memory by a helper when the run starts, so a draw
// that needs one does not open a file in the middle of a frame. The folder holds the records of
// every translator version (152 548 files on 20/11/2026) and opening one took about 0.3 ms: the
// first look in a new direction of the city asked for 30 to 96 in a frame, up to 29 ms of a 53 ms
// frame. Each run adds the ones it used that were not listed yet to the version's list
// (translations\used_<stamp>.txt, written by a helper); a record not read in yet is read from its
// file as before. A record is handed out once and then dropped from memory (its variant keeps it).
struct KeptTranslations {
    std::mutex mutex;
    std::unordered_map<u64, std::vector<u8>> records[2]; // read ahead: vertex, pixel
    std::unordered_set<u64> listed[2];                   // in the list, or added to it in this run
    std::string pending;                                 // lines not written to the list yet
    std::mutex file;                                     // one writer of the list at a time
    bool started = false;
};

KeptTranslations& Kept() {
    static KeptTranslations kept;
    return kept;
}

std::wstring UsedListPath() {
    wchar_t name[64];
    std::swprintf(name, std::size(name), L"\\translations\\used_%016llx.txt",
                  static_cast<unsigned long long>(TranslatorStamp()));
    return CacheFolder() + name;
}

bool PreloadOn() {
    return Config::Get().gpu_translation_preload && Config::Get().gpu_shader_cache && !Config::Get().shader_dump &&
           !Config::Get().translator_check && TranslatorStamp() != 0;
}

void StartTranslationPreload() {
    if (!PreloadOn()) {
        return;
    }
    KeptTranslations& kept = Kept();
    {
        std::lock_guard guard(kept.mutex);
        if (kept.started) {
            return;
        }
        kept.started = true;
    }
    std::thread([] {
        KeptTranslations& kept = Kept();
        LARGE_INTEGER from;
        QueryPerformanceCounter(&from);
        std::vector<u8> text;
        if (!ReadWhole(UsedListPath(), &text, 64ull << 20)) {
            LOG_INFO(kLog, "kept translations: no list of used ones for this translator yet");
            return;
        }
        std::vector<std::pair<u32, u64>> wanted;
        size_t at = 0;
        while (at < text.size()) {
            size_t end = at;
            while (end < text.size() && text[end] != '\n') {
                ++end;
            }
            if (end - at >= 18 && (text[at] == 'v' || text[at] == 'p') && text[at + 1] == ' ') {
                const std::string hex(reinterpret_cast<const char*>(text.data() + at + 2), 16);
                const u64 key = std::strtoull(hex.c_str(), nullptr, 16);
                const u32 kind = text[at] == 'v' ? 0 : 1;
                std::lock_guard guard(kept.mutex);
                if (key != 0 && kept.listed[kind].insert(key).second) {
                    wanted.emplace_back(kind, key);
                }
            }
            at = end + 1;
        }
        u64 bytes = 0;
        u32 read = 0;
        for (const auto& [kind, key] : wanted) {
            std::vector<u8> record;
            if (!ReadWhole(kind == 0 ? VertexTranslationPath(key) : TranslationPath(key), &record, 64ull << 20)) {
                continue; // gone from the folder: translated again when a draw needs it
            }
            bytes += record.size();
            ++read;
            std::lock_guard guard(kept.mutex);
            kept.records[kind].emplace(key, std::move(record));
        }
        LOG_INFO(kLog, "kept translations: %u of the %zu this translator used before read ahead, %llu MiB, in %.0f ms",
                 read, wanted.size(), bytes >> 20, MillisecondsSince(from));
    }).detach();
}

// A kept record read ahead, taken out of memory; false: not read ahead (or not yet).
bool TakeKept(u32 kind, u64 key, std::vector<u8>* record) {
    if (!PreloadOn()) {
        return false;
    }
    KeptTranslations& kept = Kept();
    std::lock_guard guard(kept.mutex);
    const auto found = kept.records[kind].find(key);
    if (found == kept.records[kind].end()) {
        return false;
    }
    *record = std::move(found->second);
    kept.records[kind].erase(found);
    return true;
}

// The translation of `key` was used (read or made) in this run: on the version's list from now on.
void NoteKeptUse(u32 kind, u64 key) {
    if (key == 0 || !PreloadOn()) {
        return;
    }
    KeptTranslations& kept = Kept();
    std::lock_guard guard(kept.mutex);
    if (kept.listed[kind].insert(key).second) {
        char line[24];
        std::snprintf(line, sizeof(line), "%c %016llx\n", kind == 0 ? 'v' : 'p', static_cast<unsigned long long>(key));
        kept.pending += line;
    }
}

// At a frame's end: the lines noted since go to the list on a helper (no file work on this thread).
void WriteKeptUses() {
    KeptTranslations& kept = Kept();
    std::string lines;
    {
        std::lock_guard guard(kept.mutex);
        if (kept.pending.empty()) {
            return;
        }
        lines.swap(kept.pending);
    }
    std::thread([lines = std::move(lines)] {
        KeptTranslations& kept = Kept();
        std::lock_guard guard(kept.file);
        std::error_code ignored;
        std::filesystem::create_directories(CacheFolder() + L"\\translations", ignored);
        HANDLE file = CreateFileW(UsedListPath().c_str(), FILE_APPEND_DATA, FILE_SHARE_READ, nullptr, OPEN_ALWAYS,
                                  FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file == INVALID_HANDLE_VALUE) {
            return;
        }
        DWORD written = 0;
        WriteFile(file, lines.data(), static_cast<DWORD>(lines.size()), &written, nullptr);
        CloseHandle(file);
    }).detach();
}

// A kept vertex translation (SSNV) into a variant; false when it does not add up.
bool ParseVertexRecord(const std::vector<u8>& record, VertexVariant& variant) {
    if (record.size() < kVertexTranslationHeader) {
        return false;
    }
    const auto get = [&record](size_t at) {
        u32 value;
        std::memcpy(&value, record.data() + at, 4);
        return value;
    };
    const u64 text = get(16), words = get(20);
    if (get(0) != kVertexTranslationMagic || get(4) != 1 || words == 0 ||
        record.size() != kVertexTranslationHeader + text + 4 * words) {
        return false;
    }
    variant.parameters = get(8);
    variant.call_register = static_cast<s32>(get(12));
    variant.flow_fallback.assign(reinterpret_cast<const char*>(record.data() + kVertexTranslationHeader), text);
    variant.spirv.resize(words);
    std::memcpy(variant.spirv.data(), record.data() + kVertexTranslationHeader + text, 4 * words);
    return true;
}

std::vector<u8> VertexRecordOf(const VertexVariant& variant) {
    std::vector<u8> record(kVertexTranslationHeader + variant.flow_fallback.size() + 4 * variant.spirv.size());
    const auto put = [&record](size_t at, u32 value) { std::memcpy(record.data() + at, &value, 4); };
    put(0, kVertexTranslationMagic);
    put(4, 1);
    put(8, variant.parameters);
    put(12, static_cast<u32>(variant.call_register));
    put(16, static_cast<u32>(variant.flow_fallback.size()));
    put(20, static_cast<u32>(variant.spirv.size()));
    std::memcpy(record.data() + kVertexTranslationHeader, variant.flow_fallback.data(), variant.flow_fallback.size());
    std::memcpy(record.data() + kVertexTranslationHeader + variant.flow_fallback.size(), variant.spirv.data(),
                4 * variant.spirv.size());
    return record;
}

bool LoadVertexTranslation(u64 key, VertexVariant& variant) {
    std::vector<u8> record;
    if (key == 0 ||
        (!TakeKept(0, key, &record) && !ReadWhole(VertexTranslationPath(key), &record, 64ull << 20)) ||
        !ParseVertexRecord(record, variant)) {
        return false;
    }
    variant.state.store(kTranslated, std::memory_order_release);
    NoteKeptUse(0, key);
    return true;
}

void KeepVertexTranslation(u64 key, const VertexVariant& variant) {
    if (key == 0 || variant.spirv.empty()) {
        return;
    }
    NoteKeptUse(0, key);
    const std::wstring path = VertexTranslationPath(key);
    if (GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES) {
        return;
    }
    std::error_code ignored;
    std::filesystem::create_directories(CacheFolder() + L"\\translations", ignored);
    const std::vector<u8> record = VertexRecordOf(variant);
    WriteWhole(path, record.data(), record.size());
}

// ---- The lists of pipelines (gpu/pipeline_list.h): what the game's thread notes ----
// Every vertex and pixel variant notes what it is translated from (its part of a recipe), and its
// code goes to the store of code in <user_dir>\gpu\code (vs_, fr_ for fetch routines, ps_, named
// by PipelineList::CodeHash) when the store does not have it: the start translates the lists'
// programs from there. A pipeline key met for the first time in a run is turned into a recipe
// (NoteRecipe); one that neither list holds is added to the player's list at the frame's end
// (WriteListed) and said in the log.
bool ListsOn() {
    const Config::Settings& config = Config::Get();
    return config.gpu_shader_cache && !config.shader_dump && !config.user_dir.empty() && TranslatorStamp() != 0;
}

bool PrepareOn() { return ListsOn() && Config::Get().gpu_prepare_at_start; }

// What waits to be written by WriteListed: recipes for the player's list, and code for the store.
struct ListedWrites {
    std::mutex mutex;
    std::vector<std::vector<u8>> recipes;
    std::vector<std::pair<std::wstring, std::vector<u8>>> code;
    std::mutex file; // one writer at a time
};

ListedWrites& Listed() {
    static ListedWrites listed;
    return listed;
}

std::wstring CodePath(const wchar_t* kind, u64 hash) {
    wchar_t name[48];
    std::swprintf(name, std::size(name), L"\\code\\%ls_%016llx.bin", kind, static_cast<unsigned long long>(hash));
    return PipelineList::PlayerFolder() + name;
}

void StoreCode(State& s, const wchar_t* kind, u64 hash, const u8* bytes, size_t count) {
    if (!s.stored_code.insert(Mix(hash, static_cast<u64>(kind[0]))).second) {
        return;
    }
    ListedWrites& listed = Listed();
    std::lock_guard guard(listed.mutex);
    listed.code.emplace_back(CodePath(kind, hash), std::vector<u8>(bytes, bytes + count));
}

struct VertexCode {
    std::vector<u8> program;
    std::vector<u32> routine;
};

// What a new vertex variant is translated from, including any live guest PCs.
bool NoteVertexPart(State& s, PipelineList::VertexPart& part, u64 program, s32 call_register, u64 subroutine,
                    const std::vector<Gcn::BufferWords>* words, const u8* kinds, u32 kind_count,
                    VertexCode& saved) {
    const u32 bytes = CodeBytes(program);
    if (bytes == 0 || (subroutine != 0 && !RoutineWords(subroutine, &saved.routine))) {
        return false;
    }
    const auto* guest = reinterpret_cast<const u8*>(program);
    saved.program.assign(guest, guest + bytes);
    const u8* code = saved.program.data();
    const u8* routine_bytes = reinterpret_cast<const u8*>(saved.routine.data());
    part.address = program;
    part.code = PipelineList::CodeHash(code, bytes);
    part.bytes = bytes;
    part.call_register = call_register;
    part.routine_address = subroutine;
    if (subroutine != 0) {
        part.routine_code = PipelineList::CodeHash(routine_bytes, 4 * saved.routine.size());
        part.routine_words = static_cast<u32>(saved.routine.size());
    }
    part.formats_known = words != nullptr;
    if (words != nullptr) {
        for (const Gcn::BufferWords& w : *words) {
            part.buffers.push_back(w[0]);
            part.buffers.push_back(w[1]);
        }
    }
    if (kind_count != 0) {
        part.kinds.assign(kinds, kinds + kind_count);
    }
    if (!NormalizeVertexPart(s, part, code, routine_bytes)) {
        return false;
    }
    if (ListsOn() && !Config::Get().translator_check) {
        if (subroutine != 0) {
            StoreCode(s, L"fr", part.routine_code, routine_bytes, 4 * saved.routine.size());
        }
        StoreCode(s, L"vs", part.code, code, bytes);
    }
    return true;
}

Target* FindTarget(State& s, Textures::Shape& shape, u32* aspect, bool* ambiguous = nullptr);

void NoteMalformedTexture(State& s, const char* stage, u32 stage_id, u64 program, u32 binding,
                          const Gcn::ProgramResources& resources, u64 descriptor, const Gcn::TextureWords& words) {
    const u32 type = words.w[3] >> 28;
    if (type >= 8 || (words.w[0] | words.w[1] | words.w[2] | words.w[3]) == 0) {
        return; // unsupported image layouts and empty bindings are reported elsewhere
    }
    static std::set<std::tuple<u32, u64, u32>> noted;
    if (noted.size() >= 64 || !noted.emplace(stage_id, program, binding).second) {
        return;
    }
    const auto& ref = resources.textures[binding];
    LOG_WARN("gpu.texture", "malformed binding: frame %llu submission %llu pass %u %s %#llx "
                            "binding %u descriptor %#llx load %d word %u type %u "
                            "words %08x %08x %08x %08x %08x %08x %08x %08x",
             s.frame, s.submission, s.pass_number, stage, program, binding, descriptor, ref.load, ref.word, type,
             words.w[0], words.w[1], words.w[2], words.w[3], words.w[4], words.w[5], words.w[6], words.w[7]);
}

void AppendSlotBinding(State& s, const char* stage, u64 program, u32 draw, u32 i, u32 encoded, u8 kind,
                       bool target, u64 descriptor, const Gcn::TextureWords& words) {
    char line[400];
    std::snprintf(line, sizeof(line),
                  "  binding: pass=%u draw=%u submission=%llu command=%llu %s=%#llx ordinal=%u "
                  "route=%s descriptor=%#llx words=%08x/%08x/%08x/%08x/%08x/%08x/%08x/%08x ",
                  s.pass_number, draw, s.submission, s.draw_counter, stage, program, i,
                  target ? "target" : "texture", descriptor,
                  words.w[0], words.w[1], words.w[2], words.w[3], words.w[4], words.w[5], words.w[6], words.w[7]);
    s.moment_draws += line;
    s.moment_draws += s.textures.DescribeBinding(words, encoded, kind);
    s.moment_draws += '\n';
}

const VertexVariant* VertexFor(State& s, const DrawCall& draw, const Scope& scope, bool z_minus_w_to_w) {
    VertexProgram& program = s.vertex_programs[draw.program];
    const auto call_target = [&] {
        return program.call_register < 0 ? 0
             : draw.user_data[program.call_register] |
                   (static_cast<u64>(draw.user_data[program.call_register + 1]) << 32);
    };
    u64 subroutine = call_target();
    auto found_fetch = program.fetches.find(subroutine);
    if (found_fetch == program.fetches.end() || !found_fetch->second.code.MatchesGuest()) {
        VertexFetch fresh;
        fresh.layout = Gcn::AnalyzeVertexProgram(draw.program, draw.user_data, &fresh.code);
        if (program.call_register != fresh.layout.call_register) {
            program.fetches.clear();
            program.call_register = fresh.layout.call_register;
        }
        subroutine = fresh.layout.call_target;
        found_fetch = program.fetches.insert_or_assign(subroutine, std::move(fresh)).first;
    }
    VertexFetch& fetch = found_fetch->second;
    const Gcn::ProgramResources* layout = fetch.layout.ok ? &fetch.layout.resources : nullptr;
    s.vertex_resources = layout; // what the program reads (TouchProgram)
    std::vector<Gcn::BufferWords>& words = s.vertex_words;
    const bool formats_known = layout != nullptr && Config::Get().gpu_vertex_formats && EnsureMemory(s) &&
                               BufferWordsOf(s, *layout, draw.user_data, &words);
    u64 key = Mix(0xCBF29CE484222325ull, subroutine);
    if (formats_known) {
        for (const Gcn::BufferWords& w : words) {
            key = Mix(Mix(key, w[0]), w[1]);
        }
    } else {
        key = Mix(key, ~0ull);
    }
    // The textures the program reads: what kind each is belongs to the translation, as for pixel
    // programs (PixelFor). A picture the draw itself draws into reads as zero here.
    std::array<u8, Gcn::kMaxProgramTextures> kinds{};
    u64 kinds_key = 0;
    s.vertex_texture_count = 0;
    static const bool slot_report = Config::Get().moment_texture_slots;
    if (layout != nullptr && !layout->textures.empty() &&
        Gcn::ReadResources(*layout, draw.user_data, &s.vertex_textures, &s.vertex_samplers, nullptr,
                           (Config::Get().texture_timeline || slot_report) ? &s.vertex_descriptors : nullptr)) {
        const u32 count = static_cast<u32>(std::min<size_t>(s.vertex_textures.size(), Gcn::kMaxVertexTextures));
        bool reads = false;
        for (u32 i = 0; i < count; ++i) {
            State::VertexTexture& f = s.vertex_found[i];
            f.shape = Textures::ShapeOf(s.vertex_textures[i]);
            f.target = FindTarget(s, f.shape, &f.aspect);
            f.kind = f.target == nullptr            ? Textures::Kind(s.vertex_textures[i])
                     : f.aspect == kAspectStencil ? Gcn::kTextureUint
                     : f.shape.type == 13          ? Gcn::kTextureArray
                                                   : Gcn::kTexture2D;
            for (u32 n = 0; n < kMaxTargets && f.target != nullptr; ++n) {
                if (scope.colours[n] == f.target) {
                    f.kind = Gcn::kTextureNone;
                }
            }
            if (f.target != nullptr && scope.depth == f.target) {
                f.kind = Gcn::kTextureNone;
            }
            if (Config::Get().gpu_zero_texture != 0 && f.shape.address == Config::Get().gpu_zero_texture) {
                f.kind = Gcn::kTextureNone;
            }
            if (slot_report && f.kind == Gcn::kTextureNone && f.target == nullptr) {
                NoteMalformedTexture(s, "vs", 0, draw.program, i, *layout, s.vertex_descriptors[i], s.vertex_textures[i]);
            }
            kinds[i] = f.kind;
            kinds_key = Mix(kinds_key, f.kind + 1u);
            reads = reads || f.kind != Gcn::kTextureNone;
        }
        if (reads) {
            s.vertex_texture_count = count;
            key = Mix(key, kinds_key);
        } else {
            kinds_key = 0;
        }
    }
    const bool reads_textures = s.vertex_texture_count != 0;
    // The outcome of a translation, noted once by the game's thread. While it is being translated,
    // the variant comes back as it is: its draws wait (VertexVariant::state).
    const auto note = [&](VertexVariant& variant) -> const VertexVariant* {
        const u8 state = variant.state.load(std::memory_order_acquire);
        if (state == kTranslating) {
            return &variant;
        }
        if (!variant.noted) {
            variant.noted = true;
            NoteFlow(draw.program, variant.flow_fallback);
            if (state == kNotTranslated) {
                LOG_WARN(kLog, "vertex variant at %#llx is not translated: %s; draws using it are left out",
                         draw.program, variant.error.c_str());
                DumpRefused("vs", draw.program);
                ++s.vertex_failed;
            } else {
                ++s.vertex_translated;
            }
        }
        return state == kTranslated ? &variant : nullptr;
    };
    // A variant whose inputs differed is tried again on a later draw, three times at most and not
    // before half a second of frames has passed. From its first failed try until it is compared or
    // its tries run out it counts as pending (the run may end, or the variant may never be drawn
    // again, before that); one whose tries ran out is left alone and counts once per program key
    // that reaches it, including keys that share the variant.
    const auto note_gave_up = [&] {
        if (!program.check_gave_up) {
            program.check_gave_up = true;
            ++s.vertex_never_compared;
        }
    };
    const auto check = [&](const VertexVariant& variant) {
        if (variant.check_tries == kVertexCheckGaveUp) {
            note_gave_up();
            return;
        }
        if (!Config::Get().translator_check) {
            return;
        }
        const bool again = variant.check_tries != 0;
        const u32 compared = s.checked;
        if (CompareWithInterpreter(s, draw, z_minus_w_to_w, formats_known ? &words : nullptr,
                                   variant.recorded ? &variant.part : nullptr, again ? nullptr : &variant)) {
            if (again && s.vertex_check_stale_variant == &variant && s.checked != compared) {
                LOG_INFO(kLog, "translator check test: compared variant of program %#llx on attempt %u "
                               "(frame %llu, draw program %#llx)",
                         s.vertex_check_stale_program, kVertexCheckTries + 2u - variant.check_tries, s.frame,
                         draw.program);
            }
            s.vertex_check_pending -= again ? 1 : 0;
            variant.check_tries = 0;
            return;
        }
        variant.check_frame = s.frame;
        if (!again) {
            variant.check_tries = kVertexCheckTries;
            ++s.vertex_check_pending;
        } else if (--variant.check_tries == 0) {
            variant.check_tries = kVertexCheckGaveUp;
            --s.vertex_check_pending;
            note_gave_up();
        }
    };
    if (const auto found = fetch.variants.find(key); found != fetch.variants.end()) {
        const VertexVariant* result = note(*found->second);
        if (result != nullptr && result->check_tries != 0 &&
            (result->check_tries == kVertexCheckGaveUp ||
             s.frame - result->check_frame >= kVertexCheckRetryFrames)) {
            check(*result);
        }
        return result;
    }
    PipelineList::VertexPart part;
    VertexCode named_code;
    const bool identified = layout != nullptr && !Config::Get().shader_dump &&
                            NoteVertexPart(s, part, draw.program, program.call_register, subroutine,
                                           formats_known ? &words : nullptr, kinds.data(), s.vertex_texture_count,
                                           named_code);
    const u64 identity = identified ? VertexTranslationKeyOf(part) : 0;
    if (identity != 0) {
        if (const auto found = s.vertex_content.find(identity); found != s.vertex_content.end()) {
            fetch.variants.emplace(key, found->second);
            const VertexVariant* result = note(*found->second);
            if (result != nullptr && (result->check_tries == 0 ||
                                      result->check_tries == kVertexCheckGaveUp ||
                                      s.frame - result->check_frame >= kVertexCheckRetryFrames)) {
                check(*result);
            }
            return result;
        }
    }
    VertexVariant& variant = s.vertex_variants.emplace_back();
    fetch.variants.emplace(key, &variant);
    if (identified) {
        variant.part = std::move(part);
        variant.recorded = true;
        s.vertex_content.emplace(identity, &variant);
    }
    const u64 record_key = Config::Get().gpu_shader_cache && TranslatorStamp() != 0 ? identity : 0;
    const u64 load_from = Tick(s);
    const bool loaded = LoadVertexTranslation(record_key, variant);
    s.record_load_ticks += Tick(s) - load_from; // the hitch lines: time reading kept translations
    ++s.record_loads;
    if (loaded) {
        ++s.vertex_from_records;
        check(variant);
        return note(variant);
    }
    const auto translate = [&variant, record_key, kinds, reads_textures](
                               u64 address, const u32* user_data, const std::vector<Gcn::BufferWords>* known,
                               const VertexCode& named, const Gcn::CodeSnapshot* snapshot) {
        const u8* kinds_data = reads_textures ? kinds.data() : nullptr;
        Gcn::Translation translation;
        if (variant.recorded) {
            const auto* routine = named.routine.empty() ? nullptr : reinterpret_cast<const u8*>(named.routine.data());
            translation = TranslateVertexFromCode(variant.part, named.program.data(), routine, false, known, kinds_data);
        } else {
            const auto images = snapshot != nullptr ? snapshot->Images() : std::vector<Gcn::CodeImage>{};
            if (!images.empty()) {
                Gcn::SetCodeImage(&images.back());
            }
            translation = Gcn::TranslateVertexProgram(address, user_data, false, known, kinds_data);
            Gcn::SetCodeImage(nullptr);
        }
        variant.spirv = std::move(translation.spirv);
        variant.parameters = translation.parameters;
        variant.call_register = translation.call_register;
        variant.error = std::move(translation.error);
        variant.flow_fallback = std::move(translation.flow_fallback);
        if (translation.ok) {
            KeepVertexTranslation(record_key, variant); // for the next runs
        }
        variant.state.store(translation.ok ? kTranslated : kNotTranslated, std::memory_order_release);
    };
    if (TranslateAhead() && fetch.layout.ok) {
        std::array<u32, 16> user_data;
        std::memcpy(user_data.data(), draw.user_data, sizeof(user_data));
        std::optional<std::vector<Gcn::BufferWords>> known;
        if (formats_known) {
            known = words;
        }
        Gcn::CodeSnapshot code = variant.recorded ? Gcn::CodeSnapshot{} : fetch.code;
        QueueTranslation(s, [translate, address = draw.program, user_data, known,
                             named = std::move(named_code), code = std::move(code)] {
            translate(address, user_data.data(), known ? &*known : nullptr, named, &code);
        });
        return &variant;
    }
    LARGE_INTEGER start;
    QueryPerformanceCounter(&start);
    translate(draw.program, draw.user_data, formats_known ? &words : nullptr, named_code, nullptr);
    s.translate_ms += MillisecondsSince(start);
    const VertexVariant* result = note(variant);
    if (result != nullptr) {
        LOG_DEBUG(kLog, "vertex program %#llx: %zu words of SPIR-V", draw.program, variant.spirv.size());
        if (Config::Get().shader_dump) {
            DumpShader("vs", draw.program, key, variant.spirv);
            DumpCode("gcn", "vs", draw.program);
        }
        check(*result);
    }
    return result;
}

u64 Mix(u64 hash, u64 value) { return (hash ^ value) * 0x100000001B3ull; }

// The Vulkan format for a colour target's format word (bits 2..6: layout, bits 8..10: number
// type, where 6 is sRGB and 7 float). Layouts not listed draw into 16-bit floats.
VkFormat TargetFormat(u32 info) {
    const u32 layout = (info >> 2) & 0x1F, number = (info >> 8) & 7;
    const bool is_float = number == 7;
    switch (layout) {
    case 1: return VK_FORMAT_R8_UNORM;
    case 2: return is_float ? VK_FORMAT_R16_SFLOAT : VK_FORMAT_R16_UNORM;
    case 3: return VK_FORMAT_R8G8_UNORM;
    case 4: return VK_FORMAT_R32_SFLOAT;
    case 5: return is_float ? VK_FORMAT_R16G16_SFLOAT : VK_FORMAT_R16G16_UNORM;
    case 7: return VK_FORMAT_B10G11R11_UFLOAT_PACK32;
    case 8:
    case 9: return VK_FORMAT_A2B10G10R10_UNORM_PACK32;
    case 10: return number == 6 ? VK_FORMAT_R8G8B8A8_SRGB : VK_FORMAT_R8G8B8A8_UNORM;
    case 11: return VK_FORMAT_R32G32_SFLOAT;
    case 12: return is_float ? VK_FORMAT_R16G16B16A16_SFLOAT : VK_FORMAT_R16G16B16A16_UNORM;
    case 14: return VK_FORMAT_R32G32B32A32_SFLOAT;
    default: return VK_FORMAT_R16G16B16A16_SFLOAT;
    }
}


// The pictures at an address, in the order they were added (by_address); none: an empty list.
const std::vector<Target*>& PicturesAt(const State& s, u64 address) {
    static const std::vector<Target*> kNone;
    const auto found = s.by_address.find(address);
    return found != s.by_address.end() ? found->second : kNone;
}

Target* NewTarget(State& s, u64 address, u32 width, u32 height, u32 layers, VkFormat format, bool depth) {
    Target& target = s.targets.emplace_back();
    target.address = address;
    target.width = width;
    target.height = height;
    target.layers = layers;
    target.format = format;
    target.depth = depth;
    if (!CreateTargetImage(s, &target)) {
        return nullptr;
    }
    s.by_address[address].push_back(&target);
    ++s.target_changes;
    return &target;
}

// The view of a picture that a key of Target::texture_views stands for: bits 0..1 what is read
// (colour, depth, stencil), four times three bits what x, y, z, w receive, then the first layer
// and the number of layers asked for.
VkImageView MakeTextureView(State& s, const Target& target, u64 key) {
    u32 first = static_cast<u32>(key >> 16) & 0xFFFF, count = static_cast<u32>(key >> 32) & 0xFFFF;
    if (first >= target.layers) {
        first = 0;
    }
    count = count < target.layers - first ? count : target.layers - first;
    const u32 aspect = static_cast<u32>(key) & 3;
    u32 first_level = static_cast<u32>(key >> 48) & 0xF;
    if (first_level >= target.levels) {
        first_level = 0;
    }
    VkImageViewCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    info.image = target.image;
    info.viewType = VK_IMAGE_VIEW_TYPE_2D_ARRAY;
    info.format = target.format;
    info.components = VkComponentMapping{static_cast<VkComponentSwizzle>((key >> 2) & 7),
                                         static_cast<VkComponentSwizzle>((key >> 5) & 7),
                                         static_cast<VkComponentSwizzle>((key >> 8) & 7),
                                         static_cast<VkComponentSwizzle>((key >> 11) & 7)};
    info.subresourceRange = VkImageSubresourceRange{
        aspect == kAspectColour  ? static_cast<VkImageAspectFlags>(VK_IMAGE_ASPECT_COLOR_BIT)
        : aspect == kAspectDepth ? static_cast<VkImageAspectFlags>(VK_IMAGE_ASPECT_DEPTH_BIT)
                                 : static_cast<VkImageAspectFlags>(VK_IMAGE_ASPECT_STENCIL_BIT),
        first_level, target.levels - first_level, first, count != 0 ? count : 1};
    VkImageView view = VK_NULL_HANDLE;
    Check(s, Vk::vkCreateImageView(s.g->device, &info, nullptr, &view), "vkCreateImageView");
    return view;
}

bool ReplaceTextureViews(State& s, Target& target) {
    for (auto& [key, view] : target.texture_views) {
        const bool feedback = (key >> 63) != 0; // see TargetSlot
        view.view = MakeTextureView(s, target, key & ~(1ull << 63));
        if (view.slot == 0) {
            continue; // it has no slot yet (SlotAgain): slot 0 belongs to the stand-in
        }
        s.textures.ReplaceView(view.slot, view.view,
                               feedback ? VK_IMAGE_LAYOUT_ATTACHMENT_FEEDBACK_LOOP_OPTIMAL_EXT : ReadLayout(target),
                               (key & 3) == kAspectStencil);
    }
    return !s.broken;
}

// More layers for a picture: a new image. What was drawn is lost; this happens while the game
// draws its first frame.
bool Grow(State& s, Target& target, u32 layers) {
    Flush(s);
    target.layers = layers;
    ++s.target_changes;
    if (!CreateTargetImage(s, &target)) { // the old image and its views are left behind
        return false;
    }
    return ReplaceTextureViews(s, target);
}

// More layers for a picture, keeping what its layers hold: a new image, the old one copied into it.
bool GrowKeeping(State& s, Target& target, u32 layers) {
    Flush(s);
    const VkImage old_image = target.image;
    const VkImageLayout old_layout = target.layout;
    const u32 old_layers = target.layers;
    const bool nothing_drawn = target.fresh;
    target.layers = layers;
    ++s.target_changes;
    if (!CreateTargetImage(s, &target)) { // the old image and its views are left behind
        return false;
    }
    if (!nothing_drawn) {
        if (!s.recording) {
            BeginRecording(s);
        }
        ClearFresh(Direct(s), target); // the new layers start as zero
        ImageBarrier(Direct(s), old_image, AspectOf(target), old_layout, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        VkImageCopy region{};
        region.srcSubresource = VkImageSubresourceLayers{AspectOf(target), 0, 0, old_layers};
        region.dstSubresource = region.srcSubresource;
        region.extent = VkExtent3D{target.width, target.height, 1};
        Vk::vkCmdCopyImage(Direct(s), old_image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, target.image,
                           VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
    }
    return ReplaceTextureViews(s, target);
}

// The bytes one pixel of a colour picture takes in the game's memory (0: not known here).
u32 PixelBytes(VkFormat format) {
    switch (format) {
    case VK_FORMAT_R8_UNORM: return 1;
    case VK_FORMAT_R8G8_UNORM:
    case VK_FORMAT_R16_UNORM:
    case VK_FORMAT_R16_SFLOAT: return 2;
    case VK_FORMAT_R8G8B8A8_UNORM:
    case VK_FORMAT_R8G8B8A8_SRGB:
    case VK_FORMAT_B8G8R8A8_UNORM:
    case VK_FORMAT_B8G8R8A8_SRGB:
    case VK_FORMAT_A2B10G10R10_UNORM_PACK32:
    case VK_FORMAT_B10G11R11_UFLOAT_PACK32:
    case VK_FORMAT_R16G16_UNORM:
    case VK_FORMAT_R16G16_SFLOAT:
    case VK_FORMAT_R32_SFLOAT:
    case VK_FORMAT_R32_UINT: return 4;
    case VK_FORMAT_R16G16B16A16_UNORM:
    case VK_FORMAT_R16G16B16A16_SFLOAT:
    case VK_FORMAT_R32G32_SFLOAT: return 8;
    case VK_FORMAT_R32G32B32A32_SFLOAT: return 16;
    default: return 0;
    }
}

// The layer of the colour picture `t` that the address stands for: the game draws the layers of
// some stacked textures one at a time, each as a picture of its own at the layer's address (the
// particle sprites of 64x64 and their smaller levels, 189 layers each, when a scene loads), and
// then reads the whole stack through one texture at the first layer's address. ~0u: none.
u32 LayerAt(const Target& t, u64 address) {
    const u64 layer_bytes = static_cast<u64>(t.width) * t.height * PixelBytes(t.format);
    if (t.depth || layer_bytes == 0 || address < t.address || (address - t.address) % layer_bytes != 0) {
        return ~0u;
    }
    const u64 layer = (address - t.address) / layer_bytes;
    return layer < kMostStackedLayers ? static_cast<u32>(layer) : ~0u;
}

// The picture behind colour target `n` of the registers, for a draw area of the given size.
Target* ColourTarget(State& s, u32 n, u32 width, u32 height, u32* layer) {
    const u64 address = static_cast<u64>(s.ctx[0x318 + 15 * n]) << 8;
    const u32 info = s.ctx[0x31C + 15 * n];
    const VkFormat format = TargetFormat(info);
    *layer = s.ctx[0x31B + 15 * n] & 0x7FF;
    if (*layer >= kMostLayers) {
        return nullptr;
    }
    Target* target = nullptr;
    for (Target* t : PicturesAt(s, address)) {
        if (!t->depth && t->width == width && t->height == height && t->format == format) {
            target = t;
        }
    }
    if (target != nullptr && target->address != address) { // a layer of it, by its address
        *layer += LayerAt(*target, address);
    }
    if (target == nullptr && *layer == 0) {
        // The picture right before this one in the memory, of the same kind: this is its next layer.
        const u64 layer_bytes = static_cast<u64>(width) * height * PixelBytes(format);
        if (layer_bytes != 0 && address > layer_bytes) {
            // (A copy: a new entry in by_address below may move the map's lists around.)
            const std::vector<Target*> before = PicturesAt(s, address - layer_bytes);
            for (Target* t : before) {
                if (target != nullptr) {
                    break;
                }
                const u32 at = !t->depth && t->width == width && t->height == height && t->format == format
                                   ? LayerAt(*t, address)
                                   : ~0u;
                if (at == ~0u) {
                    continue;
                }
                if (at >= t->layers &&
                    !GrowKeeping(s, *t, std::min(kMostStackedLayers, std::max(at + 1, 2 * t->layers)))) {
                    return nullptr;
                }
                target = t;
                *layer = at;
                s.by_address[address].push_back(t);
                ++s.target_changes;
                if (at == 1) {
                    LOG_INFO(kLog, "the pictures at %#llx and after it (%ux%u, Vulkan format %d) are drawn one layer "
                                   "at a time: kept as the layers of one picture",
                             t->address, width, height, static_cast<int>(format));
                }
            }
        }
    }
    if (target == nullptr) {
        target = NewTarget(s, address, width, height, *layer + 1, format, false);
        if (target == nullptr) {
            return nullptr;
        }
        target->swap = (info >> 11) & 3;
        LOG_DEBUG(kLog, "colour picture at %#llx: %ux%u, format word %#x, drawn as Vulkan format %d",
                  address, width, height, info, static_cast<int>(format));
    } else if (*layer >= target->layers && !Grow(s, *target, *layer + 1)) {
        return nullptr;
    }
    return target;
}

Target* DepthTarget(State& s, u32 width, u32 height, u32* layer) {
    const u64 address = static_cast<u64>(s.ctx[0x014]) << 8;
    const u64 stencil = (s.ctx[0x011] & 1) != 0 ? static_cast<u64>(s.ctx[0x015]) << 8 : 0;
    *layer = s.ctx[0x002] & 0x7FF;
    if (*layer >= kMostLayers) {
        return nullptr;
    }
    Target* target = nullptr;
    for (Target* t : PicturesAt(s, address)) {
        if (t->depth && t->address == address && t->width == width && t->height == height) {
            target = t;
        }
    }
    if (target == nullptr) {
        target = NewTarget(s, address, width, height, *layer + 1, kDepthFormat, true);
        if (target == nullptr) {
            return nullptr;
        }
        LOG_DEBUG(kLog, "depth picture at %#llx: %ux%u (stencil at %#llx)", address, width, height, stencil);
    } else if (*layer >= target->layers && !Grow(s, *target, *layer + 1)) {
        return nullptr;
    }
    if (stencil != 0 && stencil != address && target->stencil_address != stencil) {
        target->stencil_address = stencil;
        auto& pictures = s.by_address[stencil];
        if (std::find(pictures.begin(), pictures.end(), target) == pictures.end()) {
            pictures.push_back(target);
        }
        ++s.target_changes;
    }
    return target;
}

// The picture a texture descriptor points at, if the game has drawn one there: the one of that
// size drawn into last. `aspect` says what of it the texture is.
Target* FindTarget(State& s, Textures::Shape& shape, u32* aspect, bool* ambiguous) {
    // The game uses one block of its memory for several pictures in a frame (the lighting in 16-bit
    // floats, later the final picture in 8 bits, at the same address and size): the picture kept
    // in the texture's own format is the one meant, whichever was drawn last. Without one, the
    // one drawn last (a depth picture read as numbers, a picture read through another format).
    Target* best = nullptr;
    bool best_matches = false;
    u32 candidates = 0;
    // The pictures drawn into are kept for the whole run, and the game gives their memory to
    // something else once it is done with them (the stencil mini-game's pictures, a cut-scene's):
    // an ordinary texture loaded there later, of the same size, is not that old picture. Told
    // apart by what a drawn picture can never be: block compressed (BC1..BC7). (A texture with
    // several levels where nothing was drawn for 600 frames was tried as a second sign and is not
    // one: the game draws a 64x64 picture with 6 levels once and reads it for minutes.) Owner,
    // 29/11/2026: ground quads showing a blurred bright picture in long sessions;
    // picture_reuse_check=0: as before 03/12/2026.
    static const bool reuse_check = Config::Get().picture_reuse_check;
    const bool block_compressed = shape.data_format >= 35 && shape.data_format <= 41;
    for (Target* t : PicturesAt(s, shape.address)) {
        if (t->width != shape.width || t->height != shape.height) {
            continue;
        }
        if (reuse_check && block_compressed) {
            static u32 told = 0;
            if (told < 16) {
                ++told;
                LOG_INFO(kLog, "frame %llu: the texture at %#llx (%ux%u, data format %u, %u levels) sits where a "
                               "picture was drawn (last in frame %llu): read as the texture",
                         s.frame, shape.address, shape.width, shape.height, shape.data_format, shape.levels,
                         t->written_in_frame);
            }
            continue;
        }
        if (reuse_check && shape.levels > 1 && shape.width >= 128 && s.frame > t->written_in_frame + 600) {
            static u32 noted = 0; // not acted on (see above): a line for the log of a long session
            if (noted < 16) {
                ++noted;
                LOG_INFO(kLog, "frame %llu: the texture at %#llx (%ux%u, data format %u, %u levels) reads the picture "
                               "drawn there last in frame %llu",
                         s.frame, shape.address, shape.width, shape.height, shape.data_format, shape.levels,
                         t->written_in_frame);
            }
        }
        ++candidates;
        const bool matches = !t->depth &&
                             shape.format != VK_FORMAT_UNDEFINED && t->format == shape.format;
        if (best == nullptr || (matches && !best_matches) ||
            (matches == best_matches && t->written > best->written)) {
            best = t;
            best_matches = matches;
        }
    }
    shape.base_layer = 0;
    if (ambiguous != nullptr) {
        *ambiguous = candidates > 1; // the answer may change as other pictures there are drawn into
    }
    if (best != nullptr) {
        *aspect = !best->depth ? kAspectColour : shape.address == best->address ? kAspectDepth : kAspectStencil;
        if (!best->depth && shape.address != best->address) { // a layer of it, by its address (LayerAt)
            const u32 layer = LayerAt(*best, shape.address);
            shape.base_layer = layer != ~0u ? layer : 0;
        }
    }
    return best;
}

// A texture descriptor counts components as they lie in the game's memory; a picture on the card
// holds them in the order the program that made it wrote them. Per component order of a picture
// (Target::swap), the channel of the card's picture that holds each component of the memory.
constexpr VkComponentSwizzle kInMemory[4][4] = {
    {VK_COMPONENT_SWIZZLE_R, VK_COMPONENT_SWIZZLE_G, VK_COMPONENT_SWIZZLE_B, VK_COMPONENT_SWIZZLE_A},
    {VK_COMPONENT_SWIZZLE_B, VK_COMPONENT_SWIZZLE_G, VK_COMPONENT_SWIZZLE_R, VK_COMPONENT_SWIZZLE_A},
    {VK_COMPONENT_SWIZZLE_A, VK_COMPONENT_SWIZZLE_B, VK_COMPONENT_SWIZZLE_G, VK_COMPONENT_SWIZZLE_R},
    {VK_COMPONENT_SWIZZLE_A, VK_COMPONENT_SWIZZLE_R, VK_COMPONENT_SWIZZLE_G, VK_COMPONENT_SWIZZLE_B}};

// The component order of a picture a compute program writes through a texture descriptor. The
// GPU stores what the program writes so that reading through the same descriptor gives it back:
// component c of the write lands in the memory component the descriptor reads c from. 0 when the
// descriptor is not one of the four orders (it then counts as written in memory order).
u32 OrderWrittenThrough(const Textures::Shape& shape) {
    static constexpr VkComponentSwizzle kChannel[4] = {VK_COMPONENT_SWIZZLE_R, VK_COMPONENT_SWIZZLE_G,
                                                       VK_COMPONENT_SWIZZLE_B, VK_COMPONENT_SWIZZLE_A};
    for (u32 order = 0; order < 4; ++order) {
        bool same = true;
        for (u32 c = 0; c < 4; ++c) {
            same = same && shape.select[c] >= 4 && shape.select[c] <= 7 &&
                   kInMemory[order][shape.select[c] - 4] == kChannel[c];
        }
        if (same) {
            return order;
        }
    }
    return 0;
}

// The slot of the view of `target` a texture descriptor asks for; 0 (the stand-in) when no slot
// is left.
// Whether a draw that reads `target` while drawing into it can read it in place (the feedback-loop
// layout) instead of from a copy made when the pass starts using it that way.
bool FeedbackLoop(const State& s, const Target& target) {
    return s.g->feedback_loop && Config::Get().gpu_feedback_loop && !target.depth && !target.general;
}

// The slot of a view made before. One that found no slot then (the cache had none left) asks
// again, once a frame: the textures give slots back as they go unused.
u32 SlotAgain(State& s, Target& target, TextureView& view, u64 key) {
    if (view.slot != 0 || view.view == VK_NULL_HANDLE || Config::Get().texture_views_old) {
        return view.slot;
    }
    // Asking costs a batch sent and waited for (Flush): at once only when a slot is free; when the
    // cache would have to let idle textures go first, once a second; never for a stencil view once
    // its few slots are taken (they are not given back).
    const bool integer = (key & 3) == kAspectStencil;
    const u64 now = Log::Milliseconds();
    if (!s.textures.ViewSlotFree(integer) && (integer || now - view.asked < 1000)) {
        return 0;
    }
    view.asked = now;
    Flush(s, 3); // the descriptor set changes: nothing recorded with it may be waiting
    const bool feedback = (key >> 63) != 0;
    view.slot = s.textures.AddView(view.view,
                                   target.general ? VK_IMAGE_LAYOUT_GENERAL
                                   : feedback     ? VK_IMAGE_LAYOUT_ATTACHMENT_FEEDBACK_LOOP_OPTIMAL_EXT
                                                  : ReadLayout(target),
                                   (key & 3) == kAspectStencil);
    return view.slot;
}

u32 TargetSlot(State& s, Target& target, const Textures::Shape& shape, u32 aspect, bool feedback = false) {
    const bool four = target.format != VK_FORMAT_R8_UNORM && target.format != VK_FORMAT_R16_UNORM &&
                      target.format != VK_FORMAT_R16_SFLOAT && target.format != VK_FORMAT_R32_SFLOAT &&
                      target.format != VK_FORMAT_R8G8_UNORM && target.format != VK_FORMAT_R16G16_UNORM &&
                      target.format != VK_FORMAT_R16G16_SFLOAT && target.format != VK_FORMAT_R32G32_SFLOAT;
    u64 key = aspect;
    for (u32 i = 0; i < 4; ++i) {
        const u32 select = shape.select[i];
        const VkComponentSwizzle part =
            select == 1  ? VK_COMPONENT_SWIZZLE_ONE
            : select < 4 ? VK_COMPONENT_SWIZZLE_ZERO
            : aspect != kAspectColour
                  ? (select == 4 ? VK_COMPONENT_SWIZZLE_R : VK_COMPONENT_SWIZZLE_ZERO)
                  : kInMemory[four ? target.swap : 0][select - 4];
        key |= static_cast<u64>(part) << (2 + 3 * i);
    }
    const bool stacked = shape.type == 13;
    key |= static_cast<u64>((shape.base_layer + (stacked ? shape.first_layer : 0)) & 0xFFFF) << 16;
    key |= static_cast<u64>(stacked ? shape.layers & 0xFFFF : 1) << 32;
    key |= static_cast<u64>(target.levels > 1 ? shape.first_level & 0xF : 0) << 48;
    key |= static_cast<u64>(feedback ? 1 : 0) << 63; // read while it is drawn into: another layout
    const auto found = target.texture_views.find(key);
    if (found != target.texture_views.end()) {
        return SlotAgain(s, target, found->second, key);
    }
    if (aspect == kAspectColour && shape.format != VK_FORMAT_UNDEFINED && shape.format != target.format) {
        // On the PS4 the texture's own format decides how the bytes are read; here the view has
        // the picture's format. Logged once per view, to find where the game reads a picture as
        // something else than it drew it as.
        LOG_WARN(kLog, "a texture reads the picture at %#llx (%ux%u, drawn as Vulkan format %d) as Vulkan format "
                       "%d (data format %u, number format %u): it is read as drawn",
                 target.address, target.width, target.height, static_cast<int>(target.format),
                 static_cast<int>(shape.format), shape.data_format, shape.number_format);
    }
    Flush(s, 3); // the descriptor set changes: nothing recorded with it may be waiting
    TextureView view;
    view.view = MakeTextureView(s, target, key & ~(1ull << 63));
    view.slot = view.view != VK_NULL_HANDLE
                    ? s.textures.AddView(view.view,
                                         feedback ? VK_IMAGE_LAYOUT_ATTACHMENT_FEEDBACK_LOOP_OPTIMAL_EXT
                                                  : ReadLayout(target),
                                         aspect == kAspectStencil)
                    : 0;
    view.asked = Log::Milliseconds();
    target.texture_views[key] = view;
    return view.slot;
}

// Before Slot() is asked for `texture`, the batch being recorded goes to the card when new pixels
// replace ones its draws may read (Textures::Cache::Replaces). It is not waited for: the copy of
// the new pixels is sent after it on the same queue and waits on the card for every read before
// it (SendPixels). On a card without slot arrays, where a bound texture set may not change, the
// batch is sent and waited for before any texture is added.
// gpu_look_audit: the parts a texture a draw or dispatch reads lies on, marked for this frame.
void NoteTextureUse(State& s, const Gcn::TextureWords& texture) {
    u64 address = 0, bytes = 0;
    if (s.chunk_texture_frame.empty() || !s.textures.Where(texture, &address, &bytes) || address < s.memory_base ||
        address >= s.memory_base + s.memory_size) {
        return;
    }
    const u64 first = (address - s.memory_base) / kSyncChunk;
    const u64 last = std::min<u64>((address - s.memory_base + bytes) / kSyncChunk, s.chunk_texture_frame.size() - 1);
    for (u64 n = first; n <= last; ++n) {
        s.chunk_texture_frame[n] = s.frame;
    }
}

void SendBeforeTexture(State& s, const Gcn::TextureWords& texture) {
    if (s.textures.Replaces(texture)) {
        Flush(s, 2, true);
    } else if (!s.g->slot_arrays && !s.textures.Known(texture)) {
        Flush(s, 2);
    }
}

// A texture's slot for a program: SendBeforeTexture (with `send_before`) and then Slot, or, for a
// texture on the card and unchanged (most of them), its slot from one look into the cache
// (Textures::Cache::SteadySlot: then nothing has to be sent before it).
u32 TextureSlot(State& s, const Gcn::TextureWords& texture, bool send_before, bool may_wait, u64 descriptor,
                u32 binding = 0) {
    u32 slot = 0;
    if (s.textures.SteadySlot(texture, &slot)) {
        return slot;
    }
    if (send_before) {
        SendBeforeTexture(s, texture);
    }
    return s.textures.Slot(texture, may_wait, descriptor, binding);
}

// A picture of the game's that a draw reads as a texture.
struct TextureUse {
    Target* target;
    bool while_drawn; // the draw also draws into it: its copy is read
};

// ---- Translations of pixel programs kept between runs ----
// Translating a pixel program takes the helpers a millisecond or more, and until it is done its
// draws are left out: on every run's first use (the city's load: thousands of draws). A
// translation depends on the program's code and on the state in PixelSetup, and on the
// translator itself: so a record's name is a hash of the code, of every field of the setup, of
// gpu_spirv_salt and of the translator's source files (TranslatorStamp: a build that changes the
// translator makes them all again, once). Records: local\cache\<name>\translations\ps_<hash>.bin,
// header below, then the flow-fallback text, then the SPIR-V.
//   0 "SSNT", version   8 colour targets   12 flags (1: reads textures)   16 instructions
//   20 blocks   24 flow-fallback bytes   28 SPIR-V words   32: end of the header
constexpr u32 kTranslationMagic = 0x544E5353; // "SSNT"
constexpr u32 kTranslationVersion = 1;
constexpr size_t kTranslationHeader = 32;

// The translator as the build hashed its source files (tools/translator_stamp.cmake), and the
// switches that change what it writes: a new build that leaves the translator alone keeps the
// translations of earlier runs (20/11/2026: walking through the city on the first run after such
// a build, 9229 draws waited for a program translated again, against 5 on the second run).
// gpu_cache_by_build: this program file's size and date instead, as before (any build starts over).
u64 TranslatorStamp() {
    static const u64 stamp = [] {
        if (!Config::Get().gpu_cache_by_build && SSN_TRANSLATOR_SOURCE_HASH != 0) {
            u64 hash = Mix(Mix(0xCBF29CE484222325ull ^ 0x7357, SSN_TRANSLATOR_SOURCE_HASH),
                           Config::Get().gpu_structured_flow ? 1 : 0);
            hash = Gcn::ClipDistance() ? hash : Mix(hash, 0xC11B); // translations without the clip distance
            hash = Gcn::VertexStores() ? hash : Mix(hash, 0x57E5); // and without vertex stores
            LOG_INFO(kLog, "translations kept between runs belong to the translator's source %#llx",
                     static_cast<unsigned long long>(SSN_TRANSLATOR_SOURCE_HASH));
            return hash;
        }
        wchar_t path[MAX_PATH] = {};
        WIN32_FILE_ATTRIBUTE_DATA data{};
        if (GetModuleFileNameW(nullptr, path, MAX_PATH) == 0 ||
            !GetFileAttributesExW(path, GetFileExInfoStandard, &data)) {
            return u64{0};
        }
        u64 hash = Mix(0xCBF29CE484222325ull, data.nFileSizeLow);
        hash = Mix(Mix(hash, data.ftLastWriteTime.dwLowDateTime), data.ftLastWriteTime.dwHighDateTime);
        return hash;
    }();
    return stamp;
}

u64 PixelTranslationKeyOf(const PipelineList::PixelPart& part) {
    u64 hash = Mix(Mix(0xCBF29CE484222325ull ^ 0x50, TranslatorStamp()), Config::Get().gpu_spirv_salt);
    hash = Mix(Mix(Mix(hash, part.code), part.bytes), part.address);
    for (const u32 word : part.input_control) {
        hash = Mix(hash, word);
    }
    for (const u32 word : {part.input_layout, part.export_formats, part.targets, part.sampler_degamma,
                           part.early_tests, part.dual_source, part.linear_attributes, part.whole_attributes}) {
        hash = Mix(hash, word);
    }
    for (const u8 kind : part.texture_kind) {
        hash = Mix(hash, kind);
    }
    return hash != 0 ? hash : 1;
}

std::wstring TranslationPath(u64 key) {
    wchar_t name[48];
    std::swprintf(name, std::size(name), L"\\translations\\ps_%016llx.bin", static_cast<unsigned long long>(key));
    return CacheFolder() + name;
}

// A kept pixel translation (SSNT) into a variant; false when it does not add up.
bool ParsePixelRecord(const std::vector<u8>& record, PixelVariant& variant) {
    if (record.size() < kTranslationHeader) {
        return false;
    }
    const auto get = [&record](size_t at) {
        u32 value;
        std::memcpy(&value, record.data() + at, 4);
        return value;
    };
    const u64 text = get(24), words = get(28);
    if (get(0) != kTranslationMagic || get(4) != kTranslationVersion ||
        record.size() != kTranslationHeader + text + 4 * words || words == 0) {
        return false;
    }
    variant.targets = get(8);
    variant.reads_textures = (get(12) & 1) != 0;
    variant.instructions = get(16);
    variant.blocks = get(20);
    variant.flow_fallback.assign(reinterpret_cast<const char*>(record.data() + kTranslationHeader), text);
    variant.spirv.resize(words);
    std::memcpy(variant.spirv.data(), record.data() + kTranslationHeader + text, 4 * words);
    return true;
}

std::vector<u8> PixelRecordOf(const PixelVariant& variant) {
    std::vector<u8> record(kTranslationHeader + variant.flow_fallback.size() + 4 * variant.spirv.size());
    const auto put = [&record](size_t at, u32 value) { std::memcpy(record.data() + at, &value, 4); };
    put(0, kTranslationMagic);
    put(4, kTranslationVersion);
    put(8, variant.targets);
    put(12, variant.reads_textures ? 1 : 0);
    put(16, variant.instructions);
    put(20, variant.blocks);
    put(24, static_cast<u32>(variant.flow_fallback.size()));
    put(28, static_cast<u32>(variant.spirv.size()));
    std::memcpy(record.data() + kTranslationHeader, variant.flow_fallback.data(), variant.flow_fallback.size());
    std::memcpy(record.data() + kTranslationHeader + variant.flow_fallback.size(), variant.spirv.data(),
                4 * variant.spirv.size());
    return record;
}

// A kept translation into a fresh variant (the game's thread): true when it was there and whole.
bool LoadPixelTranslation(u64 key, PixelVariant& variant) {
    std::vector<u8> record;
    if (key == 0 || (!TakeKept(1, key, &record) && !ReadWhole(TranslationPath(key), &record, 64ull << 20)) ||
        !ParsePixelRecord(record, variant)) {
        return false;
    }
    variant.state.store(kTranslated, std::memory_order_release);
    NoteKeptUse(1, key);
    return true;
}

// Keeps a translation just made (whichever thread made it), once.
void KeepPixelTranslation(u64 key, const PixelVariant& variant) {
    if (key == 0 || variant.spirv.empty()) {
        return;
    }
    NoteKeptUse(1, key);
    const std::wstring path = TranslationPath(key);
    if (GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES) {
        return;
    }
    std::error_code ignored;
    std::filesystem::create_directories(CacheFolder() + L"\\translations", ignored);
    const std::vector<u8> record = PixelRecordOf(variant);
    WriteWhole(path, record.data(), record.size());
}

Gcn::PixelSetup SetupOf(const PipelineList::PixelPart& part) {
    Gcn::PixelSetup setup{};
    std::memcpy(setup.input_control, part.input_control, sizeof(setup.input_control));
    setup.input_layout = part.input_layout;
    setup.export_formats = part.export_formats;
    setup.targets = part.targets;
    setup.sampler_degamma = part.sampler_degamma;
    setup.early_tests = part.early_tests;
    setup.dual_source = part.dual_source;
    setup.linear_attributes = part.linear_attributes;
    setup.whole_attributes = part.whole_attributes;
    std::memcpy(setup.texture_kind, part.texture_kind, sizeof(setup.texture_kind));
    return setup;
}

// A new pixel variant (not a test one: PixelFor leaves those out): what it is translated from.
bool NotePixelPart(State& s, PipelineList::PixelPart& part, u64 address, const Gcn::PixelSetup& setup,
                   std::vector<u8>& saved) {
    const u32 bytes = CodeBytes(address);
    if (bytes == 0) {
        return false;
    }
    const auto* guest = reinterpret_cast<const u8*>(address);
    saved.assign(guest, guest + bytes);
    const u8* code = saved.data();
    part.address = address;
    part.code = PipelineList::CodeHash(code, bytes);
    part.bytes = bytes;
    std::memcpy(part.input_control, setup.input_control, sizeof(part.input_control));
    part.input_layout = setup.input_layout;
    part.export_formats = setup.export_formats;
    part.targets = setup.targets;
    part.sampler_degamma = setup.sampler_degamma;
    part.early_tests = setup.early_tests;
    part.dual_source = setup.dual_source;
    part.linear_attributes = setup.linear_attributes;
    part.whole_attributes = setup.whole_attributes;
    std::memcpy(part.texture_kind, setup.texture_kind, sizeof(part.texture_kind));
    if (!NormalizePixelPart(s, part, code)) {
        return false;
    }
    if (ListsOn() && !Config::Get().translator_check) {
        StoreCode(s, L"ps", part.code, code, bytes);
    }
    return true;
}

// ---- The lists of pipelines: recipes met in play, the driver's cache ----
PipelineList::Recipe RecipeOf(const PipelineKey& key) {
    PipelineList::Recipe recipe;
    recipe.vertex = key.vertex->part;
    recipe.vertex.call_register = key.vertex->call_register; // the translation's
    recipe.has_pixel = key.pixel != nullptr;
    if (recipe.has_pixel) {
        recipe.pixel = key.pixel->part;
    }
    recipe.flags = (key.depth ? 1 : 0) | (key.depth_clamp ? 2 : 0) | (key.stand_in ? 4 : 0) | (key.z_minus_w_to_w ? 8 : 0);
    recipe.topology = static_cast<u32>(key.topology);
    recipe.write_mask = key.write_mask;
    for (u32 n = 0; n < kMaxTargets; ++n) {
        recipe.formats[n] = static_cast<u32>(key.formats[n]);
        recipe.blend[n] = key.blend[n];
    }
    return recipe;
}

// A pipeline key met for the first time in this run (the game's thread). With gpu_prepare_at_start
// every pipeline of the lists was made before the first frame, so one that is not there is said:
// one line per key, which is what the lists miss.
void NoteRecipe(State& s, const PipelineKey& key, bool ready, u64 vertex_address, u64 pixel_address) {
    if (!ListsOn() || Config::Get().translator_check || key.capture || key.vertex == nullptr || !key.vertex->recorded ||
        (key.pixel != nullptr && !key.pixel->recorded)) {
        return;
    }
    std::vector<u8> recipe = PipelineList::Encode(RecipeOf(key));
    const u64 id = PipelineList::Id(recipe);
    if (!s.listed_recipes.insert(id).second) {
        if (!ready && s.prepared_at_start) {
            ++s.recipes_missed;
            LOG_INFO(kLog, "frame %llu: pipeline %016llx is listed but was not made at the start (vertex program %#llx, "
                           "pixel program %#llx): made now, its draws are left out until it is ready",
                     s.frame, static_cast<unsigned long long>(id), vertex_address, pixel_address);
        }
        return;
    }
    ++s.recipes_new;
    LOG_INFO(kLog, "frame %llu: pipeline %016llx is in no list (vertex program %#llx, pixel program %#llx)%s; added to "
                   "the player's list",
             s.frame, static_cast<unsigned long long>(id), vertex_address, pixel_address,
             ready ? ", made from an earlier run's record" : ": made now, its draws are left out until it is ready");
    ListedWrites& listed = Listed();
    std::lock_guard guard(listed.mutex);
    listed.recipes.push_back(std::move(recipe));
}

// At a frame's end: the recipes and code noted since are written by a helper (no file work on this thread).
void WriteListed() {
    ListedWrites& listed = Listed();
    std::vector<std::vector<u8>> recipes;
    std::vector<std::pair<std::wstring, std::vector<u8>>> code;
    {
        std::lock_guard guard(listed.mutex);
        if (listed.recipes.empty() && listed.code.empty()) {
            return;
        }
        recipes.swap(listed.recipes);
        code.swap(listed.code);
    }
    std::thread([recipes = std::move(recipes), code = std::move(code)] {
        ListedWrites& listed = Listed();
        std::lock_guard guard(listed.file);
        if (!code.empty()) { // first: a recipe on the list has its code in the store
            std::error_code ignored;
            std::filesystem::create_directories(PipelineList::PlayerFolder() + L"\\code", ignored);
            for (const auto& [path, bytes] : code) {
                if (GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES) {
                    WriteWhole(path, bytes.data(), bytes.size());
                }
            }
        }
        if (!recipes.empty() && !PipelineList::Append(PipelineList::PlayerListPath(), recipes)) {
            LOG_WARN(kLog, "%zu recipes of pipelines could not be added to %ls", recipes.size(),
                     PipelineList::PlayerListPath().c_str());
        }
    }).detach();
}

// The driver's pipeline cache (VkPipelineCache), kept in <user_dir>\gpu\driver_cache.bin: what the
// driver made in earlier runs is found there, so a start after the first makes its pipelines
// quickly (the drivers also keep caches of their own; this one works the same on every card).
// The kept data are handed over only when their header names this card, its driver's cache
// version (VkPipelineCacheHeaderVersionOne: size, version, vendor, device, the cache's UUID).
std::wstring DriverCachePath() { return PipelineList::PlayerFolder() + L"\\driver_cache.bin"; }

void OpenDriverCache(State& s) {
    if (s.pipeline_cache != VK_NULL_HANDLE || Config::Get().user_dir.empty()) {
        return;
    }
    VkPhysicalDeviceProperties properties{};
    Vk::vkGetPhysicalDeviceProperties(s.g->physical, &properties);
    std::vector<u8> data;
    const bool read = ReadWhole(DriverCachePath(), &data, (2ull << 30) - 1);
    bool fits = false;
    if (read && data.size() >= 16 + VK_UUID_SIZE) {
        u32 head[4];
        std::memcpy(head, data.data(), sizeof(head));
        fits = head[0] >= 16 + VK_UUID_SIZE && head[0] <= data.size() && head[1] == VK_PIPELINE_CACHE_HEADER_VERSION_ONE &&
               head[2] == properties.vendorID && head[3] == properties.deviceID &&
               std::memcmp(data.data() + 16, properties.pipelineCacheUUID, VK_UUID_SIZE) == 0;
    }
    VkPipelineCacheCreateInfo info{VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO};
    info.initialDataSize = fits ? data.size() : 0;
    info.pInitialData = fits ? data.data() : nullptr;
    VkResult result = Vk::vkCreatePipelineCache(s.g->device, &info, nullptr, &s.pipeline_cache);
    if (result != VK_SUCCESS && fits) {
        fits = false;
        info.initialDataSize = 0;
        info.pInitialData = nullptr;
        result = Vk::vkCreatePipelineCache(s.g->device, &info, nullptr, &s.pipeline_cache);
    }
    if (result != VK_SUCCESS) {
        s.pipeline_cache = VK_NULL_HANDLE;
        LOG_WARN(kLog, "vkCreatePipelineCache: %s; pipelines are made without a cache of our own",
                 Vk::ResultName(result));
        return;
    }
    if (fits) {
        LOG_INFO(kLog, "the driver's pipeline cache of earlier runs: %llu KiB", static_cast<unsigned long long>(data.size() >> 10));
    } else {
        LOG_INFO(kLog, "the driver's pipeline cache starts empty%s",
                 read ? " (the kept one is of another card or driver)" : "");
    }
}

u32 PipelinesMade(const State& s) {
    return s.made.load(std::memory_order_relaxed) + s.prepared_made.load(std::memory_order_relaxed) +
           s.premade_made.load(std::memory_order_relaxed) + s.compute_translated;
}

void SaveDriverCache(State& s) {
    if (s.pipeline_cache == VK_NULL_HANDLE) {
        return;
    }
    std::vector<u8> data;
    VkResult result = VK_INCOMPLETE;
    for (u32 attempt = 0; attempt < 3 && result == VK_INCOMPLETE; ++attempt) { // it may grow meanwhile
        size_t size = 0;
        if (Vk::vkGetPipelineCacheData(s.g->device, s.pipeline_cache, &size, nullptr) != VK_SUCCESS || size == 0) {
            return;
        }
        data.resize(size);
        result = Vk::vkGetPipelineCacheData(s.g->device, s.pipeline_cache, &size, data.data());
        data.resize(size);
    }
    if (result != VK_SUCCESS) {
        return;
    }
    std::error_code ignored;
    std::filesystem::create_directories(PipelineList::PlayerFolder(), ignored);
    if (!WriteWhole(DriverCachePath(), data.data(), data.size())) {
        LOG_WARN(kLog, "the driver's pipeline cache could not be written to %ls", DriverCachePath().c_str());
    }
}

// Now and then (OnFlip): written again by a helper when pipelines were made since.
void SaveDriverCacheLater(State& s) {
    const u32 made = PipelinesMade(s);
    if (s.pipeline_cache == VK_NULL_HANDLE || made == s.cache_saved_made || s.cache_saving.exchange(true)) {
        return;
    }
    s.cache_saved_made = made;
    std::thread([&s] {
        SaveDriverCache(s);
        s.cache_saving.store(false);
    }).detach();
}

// The recipes of both lists, each once (the shipped list first), and the names of the code in the
// store. A player's list of another version is put aside, and a new one started.
std::vector<std::vector<u8>> LoadListed(State& s) {
    std::vector<std::vector<u8>> recipes;
    if (!ListsOn()) {
        return recipes;
    }
    std::vector<std::vector<u8>> lists[2];
    std::string why;
    const std::wstring shipped = PipelineList::ShippedListPath();
    if (shipped.empty()) {
        LOG_INFO(kLog, "lists of pipelines: none shipped with the port (assets\\pipelines.bin)");
    } else if (!PipelineList::Read(shipped, &lists[0], &why)) {
        LOG_WARN(kLog, "lists of pipelines: %ls is not read: %s", shipped.c_str(), why.c_str());
    }
    const std::wstring mine = PipelineList::PlayerListPath();
    if (!PipelineList::Read(mine, &lists[1], &why) && GetFileAttributesW(mine.c_str()) != INVALID_FILE_ATTRIBUTES) {
        LOG_WARN(kLog, "lists of pipelines: %ls is not read (%s): put aside as pipelines.old.bin, a new one is started",
                 mine.c_str(), why.c_str());
        MoveFileExW(mine.c_str(), (PipelineList::PlayerFolder() + L"\\pipelines.old.bin").c_str(),
                    MOVEFILE_REPLACE_EXISTING);
    }
    const size_t from_shipped = lists[0].size(), from_player = lists[1].size();
    for (std::vector<std::vector<u8>>& list : lists) {
        for (std::vector<u8>& record : list) {
            if (s.listed_recipes.insert(PipelineList::Id(record)).second) {
                recipes.push_back(std::move(record));
            }
        }
    }
    std::error_code error;
    for (const auto& entry : std::filesystem::directory_iterator(PipelineList::PlayerFolder() + L"\\code", error)) {
        const std::wstring name = entry.path().stem().native();
        if (name.size() == 19 && name[2] == L'_') {
            s.stored_code.insert(Mix(std::wcstoull(name.c_str() + 3, nullptr, 16), static_cast<u64>(name[0])));
        }
    }
    LOG_INFO(kLog, "lists of pipelines: %zu recipes (%zu shipped, %zu in %ls); the code of %zu programs kept",
             recipes.size(), from_shipped, from_player, mine.c_str(), s.stored_code.size());
    return recipes;
}

// ---- Everything made before the game's first frame (gpu_prepare_at_start) ----
// The game's thread stops at its first draw or dispatch (StartPrepare, when the card gets the
// game's memory) until every compute program of the cache and every pipeline of the lists is
// translated and made, on every processor, with a progress window (the window's title is hidden
// in fullscreen). Translations come from the bundle of the last preparation (TranslationBundle),
// else from their files, else from the translator; the driver makes the pipelines, with its
// cache (OpenDriverCache). From then on, a draw shares its prepared pipeline and a
// dispatch its compute pipeline (Prepared); only what no list holds is made during play.

// Runs work(0) .. work(count - 1) on every processor and waits, saying how far it is in the
// progress window (`what`: a text with two %u, done and count) ten times a second.
void OnAllCores(size_t count, const std::function<void(size_t)>& work, const wchar_t* what) {
    if (count == 0) {
        return;
    }
    std::atomic<size_t> next{0}, done{0};
    const u32 cores = std::max(1u, std::thread::hardware_concurrency());
    const u32 threads = count < cores ? static_cast<u32>(count) : cores;
    std::vector<std::thread> pool;
    for (u32 i = 0; i < threads; ++i) {
        pool.emplace_back([&] {
            for (size_t n = next.fetch_add(1); n < count; n = next.fetch_add(1)) {
                work(n);
                done.fetch_add(1, std::memory_order_release);
            }
        });
    }
    wchar_t text[200];
    for (size_t finished = done.load(std::memory_order_acquire); finished < count;
         finished = done.load(std::memory_order_acquire)) {
        std::swprintf(text, std::size(text), what, static_cast<u32>(finished), static_cast<u32>(count));
        Host::ProgressWindow::Set(text, static_cast<double>(finished) / static_cast<double>(count));
        Sleep(100);
    }
    for (std::thread& thread : pool) {
        thread.join();
    }
}

std::wstring BundlePath() {
    wchar_t name[64];
    std::swprintf(name, std::size(name), L"\\translations\\prepared_%016llx.bin",
                  static_cast<unsigned long long>(TranslatorStamp()));
    return CacheFolder() + name;
}

constexpr u32 kBundleMagic = 0x424E5353; // "SSNB"
constexpr size_t kBundleHeader = 24;

// The game's folders and gpu_spirv_salt: a bundle made for others is not read.
u64 BundleMark() {
    const Config::Settings& config = Config::Get();
    const std::wstring folders = config.game_base_dir + L"|" + config.game_patch_dir;
    return Mix(PipelineList::CodeHash(reinterpret_cast<const u8*>(folders.data()), folders.size() * sizeof(wchar_t)),
               config.gpu_spirv_salt);
}

// Reads the last preparation's bundle and starts collecting (TakeBundled, AddBundled).
void LoadBundle() {
    TranslationBundle& b = Bundle();
    std::vector<u8> file;
    u32 entries = 0;
    if (ReadWhole(BundlePath(), &file, (2ull << 30) - 1) && file.size() >= kBundleHeader) {
        u32 head[2];
        u64 stamp = 0, mark = 0;
        std::memcpy(head, file.data(), 8);
        std::memcpy(&stamp, file.data() + 8, 8);
        std::memcpy(&mark, file.data() + 16, 8);
        if (head[0] == kBundleMagic && head[1] == 1 && stamp == TranslatorStamp() && mark == BundleMark()) {
            std::lock_guard guard(b.mutex);
            size_t at = kBundleHeader;
            while (file.size() - at >= 16) {
                u32 kind = 0, bytes = 0;
                u64 key = 0;
                std::memcpy(&kind, file.data() + at, 4);
                std::memcpy(&bytes, file.data() + at + 4, 4);
                std::memcpy(&key, file.data() + at + 8, 8);
                if (kind >= std::size(b.have) || file.size() - at - 16 < bytes) {
                    break;
                }
                const auto from = file.begin() + static_cast<std::ptrdiff_t>(at + 16);
                b.have[kind].emplace(key, std::vector<u8>(from, from + bytes));
                at += 16 + static_cast<size_t>(bytes);
                ++entries;
            }
        }
    }
    std::lock_guard guard(b.mutex);
    b.collecting = true;
    b.added = 0;
    LOG_INFO(kLog, "start: %u translations of the last preparation read (%llu MiB)", entries,
             static_cast<unsigned long long>(file.size() >> 20));
}

// Whether the bundle holds this record (not taken: the preparation takes it later).
bool InBundle(u32 kind, u64 key) {
    TranslationBundle& b = Bundle();
    std::lock_guard guard(b.mutex);
    return b.have[kind].count(key) != 0 || b.used[kind].count(key) != 0;
}

// Stops collecting; the bundle is written again when this preparation used something it did not
// hold, or left some of it unused. Returns how many records were new.
u32 WriteBundle() {
    TranslationBundle& b = Bundle();
    std::lock_guard guard(b.mutex);
    b.collecting = false;
    size_t left = 0;
    for (const auto& have : b.have) {
        left += have.size();
    }
    const u32 added = b.added;
    if (added != 0 || left != 0) {
        std::error_code ignored;
        std::filesystem::create_directories(CacheFolder() + L"\\translations", ignored);
        const std::wstring path = BundlePath(), partial = path + L".part";
        const HANDLE file = CreateFileW(partial.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                                        FILE_ATTRIBUTE_NORMAL, nullptr);
        bool whole = file != INVALID_HANDLE_VALUE;
        const auto write = [&](const void* data, size_t bytes) {
            DWORD written = 0;
            whole = whole && WriteFile(file, data, static_cast<DWORD>(bytes), &written, nullptr) && written == bytes;
        };
        const u32 head[2] = {kBundleMagic, 1};
        const u64 stamp = TranslatorStamp(), mark = BundleMark();
        write(head, sizeof(head));
        write(&stamp, 8);
        write(&mark, 8);
        for (u32 kind = 0; kind < std::size(b.used); ++kind) {
            for (const auto& [key, record] : b.used[kind]) {
                const u32 entry[2] = {kind, static_cast<u32>(record.size())};
                write(entry, sizeof(entry));
                write(&key, 8);
                write(record.data(), record.size());
            }
        }
        if (file != INVALID_HANDLE_VALUE) {
            CloseHandle(file);
        }
        if (whole && MoveFileExW(partial.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING)) {
            // The bundles of other translators are of no more use.
            std::error_code error;
            for (const auto& entry : std::filesystem::directory_iterator(CacheFolder() + L"\\translations", error)) {
                const std::wstring name = entry.path().filename().native();
                if (name.rfind(L"prepared_", 0) == 0 && entry.path().native() != path) {
                    std::filesystem::remove(entry.path(), error);
                }
            }
        } else {
            LOG_WARN(kLog, "start: the bundle of translations could not be written to %ls", path.c_str());
        }
    }
    for (u32 kind = 0; kind < std::size(b.used); ++kind) {
        b.have[kind].clear();
        b.used[kind].clear();
    }
    return added;
}

constexpr const wchar_t* kCodeKinds[] = {L"vs", L"fr", L"ps"};
using CodeStore = std::unordered_map<u64, std::vector<u8>>[std::size(kCodeKinds)];
using CodeRequests = std::unordered_map<u64, size_t>[std::size(kCodeKinds)];

// Match the required stage or fetch routine by both size and code hash. The marker records
// the lookup method as well as the requests so an older negative result is tried again.
void FindPackCode(State& s, const CodeRequests& missing, CodeStore& code) {
    const Config::Settings& config = Config::Get();
    const size_t wanted = missing[0].size() + missing[1].size() + missing[2].size();
    if (wanted == 0 || config.game_base_dir.empty()) {
        return;
    }
    u64 mark = Mix(BundleMark(), 2); // includes fetch routines since version 2
    for (u32 kind = 0; kind < std::size(missing); ++kind) {
        std::map<u64, size_t> sorted(missing[kind].begin(), missing[kind].end());
        mark = Mix(Mix(mark, kind), sorted.size());
        for (const auto& [hash, bytes] : sorted) {
            mark = Mix(Mix(mark, hash), bytes);
        }
    }
    char text[24];
    std::snprintf(text, sizeof(text), "%016llx\n", static_cast<unsigned long long>(mark));
    const std::wstring marker = PipelineList::PlayerFolder() + L"\\code\\searched.txt";
    std::vector<u8> before;
    if (ReadWhole(marker, &before, 64) && std::string(before.begin(), before.end()) == text) {
        LOG_INFO(kLog, "start: the code of %zu programs of the lists is neither kept nor in the game's packs (looked "
                       "for before)",
                 wanted);
        return;
    }
    LOG_INFO(kLog, "start: looking for the code of %zu programs of the lists in the game's shader packs", wanted);
    std::error_code ignored;
    std::filesystem::create_directories(PipelineList::PlayerFolder() + L"\\code", ignored);
    size_t found = 0;
    const auto accept = [&](u32 kind, const u8* bytes, size_t count) {
        const u64 hash = PipelineList::CodeHash(bytes, count);
        const auto need = missing[kind].find(hash);
        if (need == missing[kind].end() || need->second != count ||
            !code[kind].try_emplace(hash, bytes, bytes + count).second) {
            return;
        }
        ++found;
        if (WriteWhole(CodePath(kCodeKinds[kind], hash), bytes, count)) {
            s.stored_code.insert(Mix(hash, static_cast<u64>(kCodeKinds[kind][0])));
        }
    };
    std::function<void(const ShaderPacks::OtherProgram&)> stages;
    if (!missing[0].empty() || !missing[2].empty()) {
        stages = [&](const ShaderPacks::OtherProgram& program) {
            if (program.kind <= 1) {
                accept(program.kind == 1 ? 0 : 2, program.code, program.bytes);
            }
        };
    }
    std::function<void(const ShaderPacks::FetchRoutine&)> fetch;
    if (!missing[1].empty()) {
        fetch = [&](const ShaderPacks::FetchRoutine& routine) {
            accept(1, routine.code, 4ull * routine.words);
        };
    }
    Gpu::ShaderPacks::Scan(
        config.game_base_dir, config.game_patch_dir, {},
        [](u32 done, u32 packs) {
            wchar_t line[160];
            std::swprintf(line, std::size(line), L"Looking for the programs in the game's files: %u of %u packs",
                          done, packs);
            Host::ProgressWindow::Set(line, packs != 0 ? static_cast<double>(done) / packs : -1.0);
        }, stages, fetch);
    LOG_INFO(kLog, "start: the code of %zu of the %zu programs found in the game's packs", found, wanted);
    if (found < wanted) {
        WriteWhole(marker, text, std::strlen(text));
    }
}

// A program the start translates for the lists' pipelines (one per translation key).
struct StartProgram {
    bool is_pixel = false;
    u64 key = 0;
    const PipelineList::Recipe* recipe = nullptr; // the first recipe that needs it
    std::vector<u8> record;                       // its translation as kept (SSNV, SSNT)
    VertexVariant* vertex = nullptr;
    PixelVariant* pixel = nullptr;
    bool ok = false, translated = false;
    std::string error;
};

// Its translation: from the bundle, else from its file, else from the translator (which keeps it
// in its file too). The vertex program and its fetch routine each have their own code span.
// Each span is placed at the address named by the recipe, preserving any PC used as data.
void TranslateForStart(StartProgram& p, const CodeStore& code) {
    const u32 kind = p.is_pixel ? 1 : 0;
    if (TakeBundled(kind, p.key, &p.record) ||
        ReadWhole(p.is_pixel ? TranslationPath(p.key) : VertexTranslationPath(p.key), &p.record, 64ull << 20)) {
        if (p.is_pixel ? ParsePixelRecord(p.record, *p.pixel) : ParseVertexRecord(p.record, *p.vertex)) {
            AddBundled(kind, p.key, p.record);
            p.ok = true;
            return;
        }
    }
    const PipelineList::Recipe& r = *p.recipe;
    p.translated = true;
    const auto program = code[p.is_pixel ? 2 : 0].find(p.is_pixel ? r.pixel.code : r.vertex.code);
    if (program == code[p.is_pixel ? 2 : 0].end()) {
        p.error = "its code is not kept";
        return;
    }
    const std::vector<u8>& bytes = program->second;
    if (p.is_pixel) {
        const Gcn::CodeImage image{r.pixel.address, bytes.data(), bytes.size()};
        Gcn::SetCodeImage(&image);
        Gcn::Translation t = Gcn::TranslatePixelProgram(r.pixel.address, SetupOf(r.pixel));
        Gcn::SetCodeImage(nullptr);
        if (!t.ok) {
            p.error = std::move(t.error);
            return;
        }
        p.pixel->spirv = std::move(t.spirv);
        p.pixel->targets = t.targets;
        p.pixel->reads_textures = t.reads_textures;
        p.pixel->instructions = t.instructions;
        p.pixel->blocks = t.blocks;
        p.pixel->flow_fallback = std::move(t.flow_fallback);
        KeepPixelTranslation(p.key, *p.pixel);
        p.record = PixelRecordOf(*p.pixel);
    } else {
        const u8* fetch = nullptr;
        if (r.vertex.routine_address != 0) {
            const auto routine = code[1].find(r.vertex.routine_code);
            const s32 call = r.vertex.call_register;
            if (routine == code[1].end() || call < 0 || call > 14) {
                p.error = "its fetch routine is not kept";
                return;
            }
            fetch = routine->second.data();
        }
        std::vector<Gcn::BufferWords> words;
        for (size_t i = 0; i + 1 < r.vertex.buffers.size(); i += 2) {
            words.push_back(Gcn::BufferWords{r.vertex.buffers[i], r.vertex.buffers[i + 1]});
        }
        std::array<u8, Gcn::kMaxProgramTextures> kinds{};
        std::copy(r.vertex.kinds.begin(), r.vertex.kinds.end(), kinds.begin());
        Gcn::Translation t = TranslateVertexFromCode(r.vertex, bytes.data(), fetch, false,
                                                      r.vertex.formats_known ? &words : nullptr,
                                                      r.vertex.kinds.empty() ? nullptr : kinds.data());
        if (!t.ok) {
            p.error = std::move(t.error);
            return;
        }
        p.vertex->spirv = std::move(t.spirv);
        p.vertex->parameters = t.parameters;
        p.vertex->call_register = t.call_register;
        p.vertex->flow_fallback = std::move(t.flow_fallback);
        KeepVertexTranslation(p.key, *p.vertex);
        p.record = VertexRecordOf(*p.vertex);
    }
    AddBundled(kind, p.key, p.record);
    p.ok = true;
}

struct StartCounts {
    size_t recipes = 0, unreadable = 0, without_code = 0, programs = 0, translated = 0, refused = 0;
    size_t pipelines = 0, there = 0, unbounded = 0, identities = 0;
    u32 made = 0, failed = 0;
};

// Prepare the lists and publish the same translations and pipelines used by live draws.
void PrepareGraphics(State& s, const std::vector<std::vector<u8>>& listed, StartCounts* counts) {
    std::vector<PipelineList::Recipe> recipes;
    std::vector<u64> ids;
    recipes.reserve(listed.size());
    for (const std::vector<u8>& bytes : listed) {
        PipelineList::Recipe recipe;
        if (PipelineList::Decode(bytes.data(), bytes.size(), &recipe)) {
            recipes.push_back(std::move(recipe));
            ids.push_back(PipelineList::Id(bytes));
        } else {
            ++counts->unreadable;
        }
    }
    counts->recipes = recipes.size();
    if (recipes.empty()) {
        return;
    }
    // Kind 3 remembers the keys and selected addresses so a bundle hit can skip code lookup
    // and PC inspection. The original listed record still names this bundle entry.
    std::vector<std::array<u64, 2>> keys(recipes.size());
    std::vector<bool> known(recipes.size());
    for (size_t i = 0; i < recipes.size(); ++i) {
        std::vector<u8> record;
        std::array<u64, 5> reference;
        if (TakeBundled(3, ids[i], &record) && record.size() == sizeof(reference)) {
            std::memcpy(reference.data(), record.data(), sizeof(reference));
            keys[i] = {reference[0], reference[1]};
            known[i] = InBundle(0, keys[i][0]) && (!recipes[i].has_pixel || InBundle(1, keys[i][1]));
            if (known[i]) {
                recipes[i].vertex.address = reference[2];
                recipes[i].vertex.routine_address = reference[3];
                recipes[i].pixel.address = reference[4];
            }
        }
    }
    CodeStore code;
    CodeRequests missing;
    const auto load = [&](u32 kind, u64 hash, size_t bytes) {
        if (code[kind].contains(hash) || missing[kind].contains(hash)) {
            return;
        }
        std::vector<u8> read;
        if (!ReadWhole(CodePath(kCodeKinds[kind], hash), &read, 16ull << 20) || read.size() != bytes ||
            PipelineList::CodeHash(read.data(), read.size()) != hash) {
            missing[kind].try_emplace(hash, bytes);
            return;
        }
        code[kind].emplace(hash, std::move(read));
    };
    for (size_t i = 0; i < recipes.size(); ++i) {
        const PipelineList::Recipe& r = recipes[i];
        if (known[i]) {
            continue;
        }
        load(0, r.vertex.code, r.vertex.bytes);
        if (r.vertex.routine_address != 0) {
            load(1, r.vertex.routine_code, 4ull * r.vertex.routine_words);
        }
        if (r.has_pixel) {
            load(2, r.pixel.code, r.pixel.bytes);
        }
    }
    FindPackCode(s, missing, code);
    std::vector<StartProgram> programs;
    std::unordered_map<u64, size_t> program_at[2];
    struct StartPipeline {
        const PipelineList::Recipe* recipe;
        size_t vertex, pixel;
    };
    constexpr size_t kNone = ~size_t{0};
    std::vector<StartPipeline> pipelines;
    std::unordered_set<u64> identities;
    for (size_t i = 0; i < recipes.size(); ++i) {
        PipelineList::Recipe& r = recipes[i];
        if (!known[i]) {
            const auto vs = code[0].find(r.vertex.code);
            const auto fr = r.vertex.routine_address != 0 ? code[1].find(r.vertex.routine_code) : code[1].end();
            const auto ps = r.has_pixel ? code[2].find(r.pixel.code) : code[2].end();
            if (vs == code[0].end() || vs->second.size() != r.vertex.bytes ||
                (r.vertex.routine_address != 0 && (fr == code[1].end() || fr->second.size() != 4ull * r.vertex.routine_words)) ||
                (r.has_pixel && (ps == code[2].end() || ps->second.size() != r.pixel.bytes))) {
                ++counts->without_code;
                continue;
            }
            if (!NormalizeVertexPart(s, r.vertex, vs->second.data(), fr != code[1].end() ? fr->second.data() : nullptr) ||
                (r.has_pixel && !NormalizePixelPart(s, r.pixel, ps->second.data()))) {
                ++counts->unbounded;
                continue;
            }
            keys[i] = {VertexTranslationKeyOf(r.vertex), r.has_pixel ? PixelTranslationKeyOf(r.pixel) : 0};
        }
        const std::array<u64, 5> reference{keys[i][0], keys[i][1], r.vertex.address,
                                           r.vertex.routine_address, r.pixel.address};
        std::vector<u8> record(sizeof(reference));
        std::memcpy(record.data(), reference.data(), sizeof(reference));
        AddBundled(3, ids[i], record);
        const u64 identity = PipelineList::Id(PipelineList::Encode(r));
        s.listed_recipes.insert(identity);
        if (!identities.insert(identity).second) {
            continue;
        }
        const auto index = [&](u32 stage, u64 key) {
            const auto [at, added] = program_at[stage].emplace(key, programs.size());
            if (added) {
                StartProgram& p = programs.emplace_back();
                p.is_pixel = stage == 1;
                p.key = key;
                p.recipe = &r;
                if (p.is_pixel) {
                    p.pixel = &s.pixel_variants.emplace_back();
                    p.pixel->dual_source = r.pixel.dual_source != 0;
                    p.pixel->part = r.pixel;
                } else {
                    p.vertex = &s.vertex_variants.emplace_back();
                    p.vertex->part = r.vertex;
                }
            }
            return at->second;
        };
        const size_t vertex = index(0, keys[i][0]);
        pipelines.push_back(StartPipeline{&r, vertex, r.has_pixel ? index(1, keys[i][1]) : kNone});
    }
    counts->identities = identities.size();
    counts->programs = programs.size();
    OnAllCores(programs.size(), [&](size_t n) { TranslateForStart(programs[n], code); },
               L"Preparing the visual effects (2 of 3): %u of %u drawing programs");
    u32 refusals_said = 0;
    for (StartProgram& p : programs) {
        counts->translated += p.translated && p.ok ? 1 : 0;
        if (p.ok) {
            if (p.is_pixel) {
                p.pixel->recorded = true;
                p.pixel->state.store(kTranslated, std::memory_order_release);
                s.pixel_content.emplace(p.key, p.pixel);
            } else {
                p.vertex->recorded = true;
                p.vertex->state.store(kTranslated, std::memory_order_release);
                s.vertex_content.emplace(p.key, p.vertex);
            }
        } else {
            ++counts->refused;
            if (refusals_said++ < 20) {
                LOG_WARN(kLog, "start: the %s program at %#llx of a listed pipeline is not translated: %s",
                         p.is_pixel ? "pixel" : "vertex",
                         static_cast<unsigned long long>(p.is_pixel ? p.recipe->pixel.address : p.recipe->vertex.address),
                         p.error.c_str());
            }
        }
    }
    std::vector<Job> to_make;
    std::unordered_set<u64> contents;
    for (const StartPipeline& made : pipelines) {
        const StartProgram& vertex = programs[made.vertex];
        const StartProgram* pixel = made.pixel != kNone ? &programs[made.pixel] : nullptr;
        if (!vertex.ok || (pixel != nullptr && !pixel->ok)) {
            continue;
        }
        const PipelineList::Recipe& r = *made.recipe;
        PipelineKey key;
        key.vertex = vertex.vertex;
        key.pixel = pixel != nullptr ? pixel->pixel : nullptr;
        for (u32 n = 0; n < kMaxTargets; ++n) {
            key.formats[n] = static_cast<VkFormat>(r.formats[n]);
            key.blend[n] = r.blend[n];
        }
        key.write_mask = r.write_mask;
        key.topology = static_cast<VkPrimitiveTopology>(r.topology);
        key.depth = (r.flags & 1) != 0;
        key.depth_clamp = (r.flags & 2) != 0;
        key.stand_in = (r.flags & 4) != 0;
        key.z_minus_w_to_w = (r.flags & 8) != 0;
        const u64 content = PipelineContentHash(key);
        if (!contents.insert(content).second) {
            continue;
        }
        const auto [entry, added] = SharedPipeline(s, content);
        if (!added) {
            ++counts->there;
            continue;
        }
        to_make.push_back(Job{entry, key, content});
    }
    counts->pipelines = to_make.size();
    std::atomic<u32> made{0}, failed{0};
    OnAllCores(
        to_make.size(),
        [&](size_t n) {
            const Job& job = to_make[n];
            const VkPipeline pipeline = MakePipeline(s, job.key);
            PublishPipeline(s, *job.pipeline, pipeline);
            (pipeline != VK_NULL_HANDLE ? made : failed).fetch_add(1, std::memory_order_relaxed);
        },
        L"Preparing the visual effects (3 of 3): %u of %u pipelines");
    counts->made = made.load();
    counts->failed = failed.load();
    s.premade_made.fetch_add(counts->made, std::memory_order_relaxed);
}

void PrepareAtStart(State& s, const std::vector<Prepared*>& compute, const std::vector<std::vector<u8>>& recipes) {
    LARGE_INTEGER from;
    QueryPerformanceCounter(&from);
    s.prepared_at_start = true;
    LOG_INFO(kLog, "start: preparing %zu compute programs and %zu recipes of pipelines before the game's first "
                   "frame, on %u threads (gpu_prepare_at_start)",
             compute.size(), recipes.size(), std::max(1u, std::thread::hardware_concurrency()));
    LoadBundle();
    const u32 compute_made_before = s.prepared_made.load(), compute_failed_before = s.prepared_failed.load();
    OnAllCores(
        compute.size(),
        [&](size_t n) {
            Prepared& p = *compute[n];
            u8 queued = Prepared::kQueued;
            if (p.state.compare_exchange_strong(queued, Prepared::kRunning, std::memory_order_acq_rel)) {
                RunPrepared(s, p);
            }
        },
        L"Preparing the visual effects (1 of 3): %u of %u compute programs");
    const double compute_ms = MillisecondsSince(from);
    StartCounts counts;
    PrepareGraphics(s, recipes, &counts);
    const u32 added = WriteBundle();
    SaveDriverCache(s);
    s.cache_saved_made = PipelinesMade(s);
    Host::ProgressWindow::Close();
    LOG_INFO(kLog, "start: prepared in %.1f s (compute programs %.1f s): %u compute pipelines made, %u failed; %zu "
                   "recipes of pipelines (%zu not read, %zu without their programs' code, %zu with code outside its "
                   "recorded spans): %zu identities, %zu programs, %zu "
                   "translated now, %zu refused; %u pipelines made (%zu were there), %u refused; %u translations "
                   "new to the bundle",
             MillisecondsSince(from) / 1000.0, compute_ms / 1000.0, s.prepared_made.load() - compute_made_before,
             s.prepared_failed.load() - compute_failed_before, counts.recipes, counts.unreadable, counts.without_code,
             counts.unbounded, counts.identities, counts.programs, counts.translated, counts.refused,
             counts.made, counts.there, counts.failed, added);
}

// The translation of the pixel program the registers name, for the state they hold, with the
// textures and samplers it uses put on the card. Null when it cannot be had.
// gpu_pixel_memo: what PixelFor answered for the draw before, and everything the answer came from.
// A draw with the same pixel program, user data, registers (the ones PixelFor reads), pictures drawn
// into and vertex outputs, in the same frame, call of the game's and pass, with no picture added
// since, gets the same answer without looking anything up: the variant, the texture and sampler
// slots and the pictures read. Kept only when no texture of that draw was waited for. About 4 in 5
// draws keep the pipeline of the draw before (the "pace, recording" line).
constexpr u64 kMomentPictures = 8; // F8: the pictures of this many frames in a row are kept

// Whether this frame's picture is one of those a moment report keeps.
bool MomentPicture(const State& s) {
    return s.moment_first != 0 && s.frame >= s.moment_first && s.frame - s.moment_first < kMomentPictures;
}

// F8 (moment_report): something the frame being reported did not draw as the game asked. The same
// thing in many draws is one line with a count.
void MomentNote(State& s, const std::string& what, bool compute = false) {
    if (s.frame != s.moment_frame ||
        (s.moment_notes.size() >= 600 && s.moment_notes.find(what) == s.moment_notes.end())) {
        return;
    }
    State::MomentCount& note = s.moment_notes[what];
    if (note.count++ == 0) { // a dispatch belongs to no pass and draws into no picture
        note.pass = compute ? 0 : s.pass_number;
        note.target = compute ? 0 : static_cast<u64>(s.ctx[0x318]) << 8;
    }
}

constexpr const char* kWhyWaiting = "its pixels were still being prepared (the draw was left out)";
constexpr const char* kWhyView = "it is a picture the game draws and no texture slot was free for its view";
constexpr const char* kWhyKind = "its format or arrangement cannot be read here";
constexpr const char* kWhyRoom = "the texture cache had no slot for it, or could not read it";

// A texture a program reads without getting its pixels: slot 0, the white stand-in. Once in the
// log for each texture and reason ("health": such a thing is on the screen from that moment on),
// and in the moment report's list. A texture still being prepared is not white on the screen (its
// draw is left out): only the moment report lists it.
void NoteStandIn(State& s, const Textures::Shape& shape, const char* why, const char* reader, u64 program) {
    if (shape.address == 0) {
        return; // nothing bound: the PS4 reads nothing there either
    }
    // Words that are no texture at all: a type the PS4 has no texture for, or an address outside
    // the game's memory (the owner's session of 26/11: 209 "textures" of 16x1, type 2, at addresses
    // like 0x104aabd80000, all read by one pixel program in the city). The program declares a
    // texture it is handed something else for; said once per program, and not counted as a white
    // read.
    if (shape.type < 8 || shape.address < s.memory_base || shape.address >= s.memory_base + s.memory_size) {
        static std::set<u64> said;
        if (said.size() < 64 && said.insert(program).second) {
            LOG_INFO("health", "frame %llu: %s program %#llx is handed words that are not a texture where it declares one "
                               "(type %u, address %#llx, %ux%u): read as the stand-in, said once for this program",
                     s.frame, reader, program, shape.type, shape.address, shape.width, shape.height);
        }
        return;
    }
    if (why != kWhyWaiting) {
        ++s.health_white_reads;
        const std::array<u64, 3> key{shape.address, (static_cast<u64>(shape.width) << 32) | shape.height,
                                     reinterpret_cast<u64>(why)};
        if (s.health_white.size() < 256 && s.health_white.insert(key).second) {
            LOG_WARN("health", "frame %llu: the texture at %#llx (%ux%u, type %u, data format %u, number format %u) "
                               "reads as the white stand-in in %s program %#llx: %s",
                     s.frame, shape.address, shape.width, shape.height, shape.type, shape.data_format,
                     shape.number_format, reader, program, why);
        }
    }
    if (s.frame == s.moment_frame) {
        char text[400];
        std::snprintf(text, sizeof(text), "the texture at %#llx (%ux%u, type %u, formats %u/%u) gave no pixels to %s "
                                          "program %#llx: %s",
                      shape.address, shape.width, shape.height, shape.type, shape.data_format, shape.number_format,
                      reader, program, why);
        MomentNote(s, text, reader[0] == 'c');
    }
}

// The ring of small pictures: 240 frames (two seconds at 120 frames a second) of 480x270.
constexpr u32 kRingWidth = 480, kRingHeight = 270, kRingFrames = 240;
constexpr size_t kRingBytes = 4ull * kRingWidth * kRingHeight;
std::atomic<bool> g_ring_writing{false}; // a helper thread is writing the spare ring to files

bool RingOn() {
    static const bool on = Config::Get().moment_report && Config::Get().moment_ring;
    return on;
}

// Keeps a frame's small picture, as it was read back, in the ring.
void RingKeep(State& s, const u8* pixels, u64 frame) {
    if (s.ring == nullptr) {
        if (s.ring_refused) {
            return;
        }
        try { // 124 MiB: on a PC short of memory the ring is given up, nothing is thrown across the game's code
            s.ring = std::make_shared<std::vector<u8>>(kRingBytes * kRingFrames);
            s.ring_frames.assign(kRingFrames, 0);
        } catch (...) {
            s.ring = nullptr;
            s.ring_refused = true;
            LOG_WARN("moment", "no memory for the pictures before a mark: F8 keeps only what comes after it");
            return;
        }
    }
    std::memcpy(s.ring->data() + kRingBytes * s.ring_next, pixels, kRingBytes);
    s.ring_frames[s.ring_next] = frame;
    s.ring_next = (s.ring_next + 1) % kRingFrames;
}

// F8: what came before it goes to files, on a helper thread: the ring of small pictures
// (moment-<frame>-b<n>.png: n frames before the reported one), the last seconds of sound, the last
// changes of the controller and a copy of the saves as they are now (the game's last checkpoint:
// a place to start from, near what the player saw).
void MomentBefore(State& s) {
    const std::wstring folder = Config::Get().root_dir + L"\\local\\captures";
    const std::wstring stem = folder + L"\\moment-" + std::to_wstring(s.moment_first);
    std::shared_ptr<std::vector<u8>> pictures;
    std::vector<u64> frames;
    u32 next = 0;
    if (s.ring != nullptr && g_ring_writing.load()) {
        LOG_INFO("moment", "the pictures before the last mark are still being written: this mark has none");
    } else if (s.ring != nullptr) { // the rings change places: nothing is copied
        try {
            if (s.ring_spare == nullptr) { // made at the first mark
                s.ring_spare = std::make_shared<std::vector<u8>>(kRingBytes * kRingFrames);
            }
            g_ring_writing.store(true);
            pictures = s.ring;
            frames = s.ring_frames;
            next = s.ring_next;
            std::swap(s.ring, s.ring_spare);
            std::fill(s.ring_frames.begin(), s.ring_frames.end(), 0);
            s.ring_next = 0;
        } catch (...) {
            LOG_WARN("moment", "no memory for a second ring of pictures: this mark has none from before it");
        }
    }
    const u64 first = s.moment_first;
    const std::wstring title(Runtime::TitleId().begin(), Runtime::TitleId().end()); // the copy in use (EU or US)
    const std::wstring saves = Config::Get().user_dir + L"\\savedata\\" + title; // the game's own folder only
    try {
    std::thread([folder, stem, pictures, frames, next, first, saves, title] {
        try {
            std::error_code ignored;
            std::filesystem::create_directories(folder, ignored);
            Host::Sound::SaveRecent(stem + L"-sound.wav");
            const std::string input = Host::Gamepad::RecentInput();
            if (FILE* out = _wfopen((stem + L"-input.txt").c_str(), L"wb")) {
                std::fwrite(input.data(), 1, input.size(), out);
                std::fclose(out);
            }
            // The saves, file by file, each opened so that the game may write, replace or delete
            // it meanwhile (a plain copy could make the game's own save fail while it reads).
            u32 copied = 0, failed = 0;
            for (std::filesystem::recursive_directory_iterator it(saves, ignored), end; !ignored && it != end;
                 it.increment(ignored)) {
                const std::filesystem::path to =
                    std::filesystem::path(stem + L"-save\\" + title) / std::filesystem::relative(it->path(), saves, ignored);
                if (it->is_directory(ignored)) {
                    std::filesystem::create_directories(to, ignored);
                    continue;
                }
                std::filesystem::create_directories(to.parent_path(), ignored);
                const HANDLE from = CreateFileW(it->path().c_str(), GENERIC_READ,
                                                FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                                                OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
                FILE* out = from != INVALID_HANDLE_VALUE ? _wfopen(to.c_str(), L"wb") : nullptr;
                if (out == nullptr) {
                    ++failed;
                } else {
                    std::vector<u8> part(1u << 16);
                    DWORD got = 0;
                    while (ReadFile(from, part.data(), static_cast<DWORD>(part.size()), &got, nullptr) && got != 0) {
                        std::fwrite(part.data(), 1, got, out);
                    }
                    std::fclose(out);
                    ++copied;
                    // The copy keeps the file's own date: the game loads the NEWEST slot, so a copy
                    // whose slots all carry the mark's date loads another slot than the player's.
                    FILETIME written{};
                    if (GetFileTime(from, nullptr, nullptr, &written)) {
                        const HANDLE copy = CreateFileW(to.c_str(), FILE_WRITE_ATTRIBUTES, FILE_SHARE_READ, nullptr,
                                                        OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
                        if (copy != INVALID_HANDLE_VALUE) {
                            SetFileTime(copy, nullptr, nullptr, &written);
                            CloseHandle(copy);
                        }
                    }
                }
                if (from != INVALID_HANDLE_VALUE) {
                    CloseHandle(from);
                }
            }
            if (failed != 0 || copied == 0) {
                LOG_WARN("moment", "the copy of the saves has %u files, %u could not be read", copied, failed);
            }
            if (pictures != nullptr) {
                std::vector<u32> pixels(static_cast<size_t>(kRingWidth) * kRingHeight);
                u32 written = 0;
                for (u32 i = 0; i < kRingFrames; ++i) {
                    const u32 place = (next + i) % kRingFrames; // the oldest first
                    if (frames[place] == 0 || frames[place] >= first) {
                        continue;
                    }
                    const u8* p = pictures->data() + kRingBytes * place;
                    for (size_t n = 0; n < pixels.size(); ++n) {
                        pixels[n] = 0xFF000000u | (static_cast<u32>(p[4 * n]) << 16) | (static_cast<u32>(p[4 * n + 1]) << 8) |
                                    p[4 * n + 2];
                    }
                    wchar_t name[32];
                    std::swprintf(name, std::size(name), L"-b%03llu.png", first - frames[place]);
                    written += Png::Write(stem + name, pixels.data(), kRingWidth, kRingHeight) ? 1 : 0;
                }
                LOG_INFO("moment", "%u small pictures of the frames before frame %llu kept", written, first);
            }
        } catch (...) {
            LOG_WARN("moment", "could not keep everything that came before the mark");
        }
        if (pictures != nullptr) {
            g_ring_writing.store(false);
        }
    }).detach();
    } catch (...) { // no thread could be made: nothing may be thrown across the game's code
        if (pictures != nullptr) { // only the flag this mark set
            g_ring_writing.store(false);
        }
        LOG_WARN("moment", "could not keep what came before the mark: no thread");
    }
}

// gpu_wide_memo: PixelFor's answers kept by everything they were worked out from once the program's
// textures and samplers are read (the program, the descriptors' words, the registers PixelFor reads, the
// pictures drawn into, the vertex outputs, the sampler bias), for any later draw in this or a later
// frame. An answer holds while no picture was added, moved or grown (target_changes), no texture entry
// was made, dropped, sent or evicted (Textures::Cache::Structure), each texture it uses is still on
// the card unchanged (SteadyNow: the frame's one look at its bytes), and each picture it reads while
// drawing into it is read the same way. Not kept: answers with a texture read as the stand-in, one
// still being prepared, or one whose picture depends on which picture at its address was drawn last.
constexpr u32 kWideTextures = 16, kWideSamplers = 16, kWideSlots = 16384;
// The key, as words: the program's revision, the bias, the vertex outputs, the pictures drawn into, six
// registers, the counts, the attribute inputs the program reads (0x191 + n for each attribute n it
// uses: PixelFor reads no other), then the descriptors' words.
constexpr u32 kWideKeyMax = 4 + 2 * kMaxTargets + 6 + 3 + 32 + kWideTextures * 8 + kWideSamplers * 4;

struct WideKeyBuf {
    u32 words = 0;
    u32 w[kWideKeyMax];
};

// The answer first (read on a hit), then its key (compared on a hit): one run of cache lines.
struct WideAnswer {
    u64 changes = 0, structure = 0;
    const PixelVariant* variant = nullptr;
    const Gcn::ProgramResources* resources = nullptr;
    u32 use_count = 0, entry_count = 0;
    u32 target_mask = 0;
    u16 texture_slot[Gcn::kMaxProgramTextures];
    u8 sampler_slot[Gcn::kMaxProgramSamplers];
    u32 entry_slots[kWideTextures];
    const void* entries[kWideTextures];
    TextureUse uses[kWideTextures];
    bool in_place[kWideTextures];
    u32 key_words = 0;
    u32 key[kWideKeyMax];
};

struct WideMemo {
    std::vector<u64> tags = std::vector<u64>(kWideSlots);                // the key's hash per place (0: empty)
    std::vector<WideAnswer> slots = std::vector<WideAnswer>(kWideSlots);
    u64 hits = 0, misses = 0, stores = 0, stale = 0, unsteady = 0, check_same = 0, check_differ = 0;
    u64 stale_targets = 0, stale_structure = 0; // of `stale`: which stamp moved
    u64 last_changes = 0, last_structure = 0;
    u32 logged = 0;
};
WideMemo& GetWide() {
    static WideMemo wide;
    return wide;
}

u32 WideMode() {
    static const u32 mode = Config::Get().texture_timeline || Config::Get().gpu_look_audit || !Config::Get().gpu_texture_steady ||
                                   (Config::Get().button_icons_find && Config::Get().button_icons_find_all)
                               ? 0
                               : Config::Get().gpu_wide_memo;
    return mode;
}

// The key of a draw's question, and its hash (two CRC32 runs of the processor's instruction).
__attribute__((target("sse4.2"))) u64 WideKeyOf(const State& s, u64 revision, s32 bias, u32 parameters,
                                                  u32 attributes, const Scope& scope,
                                                  const std::vector<Gcn::TextureWords>& textures,
                                                  const std::vector<Gcn::SamplerWords>& samplers, WideKeyBuf* key) {
    static constexpr u32 kRegisters[6] = {0x1B3, 0x1B4, 0x1C5, 0x203, 0x2DC, 0x1E0};
    u32* w = key->w;
    u32 n = 0;
    w[n++] = static_cast<u32>(revision);
    w[n++] = static_cast<u32>(revision >> 32);
    w[n++] = static_cast<u32>(bias);
    w[n++] = parameters;
    for (u32 i = 0; i < kMaxTargets; ++i) {
        const u64 p = reinterpret_cast<u64>(scope.colours[i]);
        w[n++] = static_cast<u32>(p);
        w[n++] = static_cast<u32>(p >> 32);
    }
    for (u32 i = 0; i < 6; ++i) {
        w[n++] = s.ctx[kRegisters[i]];
    }
    w[n++] = static_cast<u32>(textures.size());
    w[n++] = static_cast<u32>(samplers.size());
    w[n++] = attributes;
    for (u32 bits = attributes; bits != 0; bits &= bits - 1) {
        w[n++] = s.ctx[0x191 + std::countr_zero(bits)];
    }
    std::memcpy(w + n, textures.data(), textures.size() * sizeof(Gcn::TextureWords));
    n += static_cast<u32>(textures.size() * 8);
    std::memcpy(w + n, samplers.data(), samplers.size() * sizeof(Gcn::SamplerWords));
    n += static_cast<u32>(samplers.size() * 4);
    key->words = n;
    u64 a = 0x9E3779B9u, b = 0x7F4A7C15u;
    u32 i = 0;
    for (; i + 2 <= n; i += 2) {
        const u64 v = w[i] | (static_cast<u64>(w[i + 1]) << 32);
        a = _mm_crc32_u64(a, v);
        b = _mm_crc32_u64(b, v ^ 0x5851F42D4C957F2Dull);
    }
    if (i < n) {
        a = _mm_crc32_u32(static_cast<u32>(a), w[i]);
        b = _mm_crc32_u32(static_cast<u32>(b), ~w[i]);
    }
    const u64 hash = (a << 32) ^ b ^ n;
    return hash != 0 ? hash : 1;
}

// The kept answer to this question, if it still holds (null otherwise).
const WideAnswer* WideFind(State& s, u64 hash, const WideKeyBuf& key, const Scope& scope) {
    WideMemo& wide = GetWide();
    const u32 at = static_cast<u32>(hash % kWideSlots);
    if (wide.tags[at] != hash) {
        ++wide.misses;
        return nullptr;
    }
    WideAnswer& a = wide.slots[at];
    if (a.key_words != key.words || std::memcmp(a.key, key.w, 4ull * key.words) != 0) {
        ++wide.misses;
        return nullptr;
    }
    if (a.changes != s.target_changes || a.structure != s.textures.Structure() ||
        a.variant->state.load(std::memory_order_acquire) != kTranslated) {
        ++wide.stale;
        wide.stale_targets += a.changes != s.target_changes ? 1 : 0;
        wide.stale_structure += a.structure != s.textures.Structure() ? 1 : 0;
        wide.tags[at] = 0;
        return nullptr;
    }
    for (u32 i = 0; i < a.use_count; ++i) {
        bool drawn = false;
        for (u32 n = 0; n < kMaxTargets; ++n) {
            drawn = drawn || scope.colours[n] == a.uses[i].target;
        }
        if (drawn != a.uses[i].while_drawn || (drawn && FeedbackLoop(s, *a.uses[i].target) != a.in_place[i])) {
            ++wide.stale;
            return nullptr;
        }
    }
    for (u32 i = 0; i < a.entry_count; ++i) {
        if (!s.textures.SteadyNow(a.entries[i], a.entry_slots[i])) {
            ++wide.unsteady;
            return nullptr; // to be sent again, or changed: the long way
        }
    }
    ++wide.hits;
    return &a;
}

struct PixelMemo {
    static constexpr u32 kRegisters[] = {0x1B3, 0x1B4, 0x1C5, 0x203, 0x2DC, 0x1E0}; // and 0x191..0x1B0
    bool valid = false;
    u64 revision = 0, frame = 0, submission = 0, pass = 0;
    u64 changes = 0; // State::target_changes: no picture added, moved or grown since (FindTarget's answers hold)
    u64 structure = 0; // Cache::Structure: no texture slot in the answer was released
    s32 bias = 0;    // State::sampler_bias the samplers were found with
    u32 parameters = 0;
    u32 user_data[16] = {};
    u32 inputs[32] = {};
    u32 registers[std::size(kRegisters)] = {};
    std::array<Target*, kMaxTargets> colours{};
    const PixelVariant* variant = nullptr;
    const Gcn::ProgramResources* resources = nullptr;
    u32 target_mask = 0;
    std::vector<u64> descriptors; // captured when moment_texture_slots is enabled
    u16 texture_slot[Gcn::kMaxProgramTextures] = {};
    u8 sampler_slot[Gcn::kMaxProgramSamplers] = {};
    std::vector<TextureUse> uses;
    std::vector<Textures::DrawTexture> trace;
    std::vector<Gcn::TextureWords> textures; // what the program read through its user data
    std::vector<Gcn::SamplerWords> samplers;
    // The textures that gave it no pixels (NoteStandIn): told again for every draw that takes this
    // answer in the frame a moment report lists.
    std::vector<std::pair<Textures::Shape, const char*>> notes;
};

PixelProgram& AnalyzedPixel(State& s, u64 address) {
    PixelProgram& program = s.pixel_programs[address];
    if (program.revision == 0 || !program.code.MatchesGuest()) {
        program = {};
        program.revision = ++s.pixel_revision;
        program.info = Gcn::AnalyzeProgram(address, &program.code);
        if (!program.info.ok) {
            LOG_WARN(kLog, "pixel program at %#llx is not translated: %s", address,
                     program.info.error.c_str());
            DumpRefused("ps", address);
            ++s.pixel_failed;
        }
    }
    return program;
}

const PixelVariant* PixelFor(State& s, const VertexVariant& vertex, const Scope& scope,
                             Gcn::ShaderConstants* constants, std::vector<TextureUse>* uses,
                             bool* textures_waiting, bool pixel_stores) {
    const u64 address = (static_cast<u64>(s.sh[Pm4::kShPgmLoPs]) << 8) |
                        (static_cast<u64>(s.sh[Pm4::kShPgmLoPs + 1] & 0xFF) << 40);
    if (address == 0) {
        return nullptr;
    }
    PixelProgram& program = AnalyzedPixel(s, address);
    if (!program.info.ok) {
        return nullptr;
    }
    static PixelMemo memo;
    static const bool tracing = Config::Get().texture_timeline;
    static const bool slot_report = Config::Get().moment_texture_slots;
    static const bool keep_memo = Config::Get().gpu_pixel_memo;
    const bool memo_on = keep_memo && !pixel_stores;
    ++s.pace_pixel_asks;
    const bool reported = s.frame == s.moment_frame; // the moment report lists what every draw reads
    static std::vector<std::pair<Textures::Shape, const char*>> notes; // of the draw being worked out
    if (memo_on) {
        const u32* data = &s.sh[Pm4::kShPgmLoPs + 4];
        bool same = memo.valid && memo.revision == program.revision && memo.frame == s.frame &&
                    memo.submission == s.submission && memo.pass == s.pass && memo.changes == s.target_changes &&
                    memo.structure == s.textures.Structure() && memo.bias == s.sampler_bias && memo.parameters == vertex.parameters && memo.colours == scope.colours &&
                    std::memcmp(memo.user_data, data, sizeof(memo.user_data)) == 0 &&
                    std::memcmp(memo.inputs, &s.ctx[0x191], sizeof(memo.inputs)) == 0;
        for (size_t i = 0; same && i < std::size(PixelMemo::kRegisters); ++i) {
            same = memo.registers[i] == s.ctx[PixelMemo::kRegisters[i]];
        }
        if (same && memo.variant->state.load(std::memory_order_acquire) == kTranslated) {
            s.pixel_resources = memo.resources;
            std::memcpy(constants->pixel_user_data, data, sizeof(constants->pixel_user_data));
            std::memcpy(constants->texture_slot, memo.texture_slot, sizeof(memo.texture_slot));
            std::memcpy(constants->sampler_slot, memo.sampler_slot, sizeof(memo.sampler_slot));
            uses->insert(uses->end(), memo.uses.begin(), memo.uses.end());
            if (tracing) {
                s.textures.UseDrawTextures(memo.trace);
            }
            for (size_t i = 0; reported && i < memo.notes.size(); ++i) {
                NoteStandIn(s, memo.notes[i].first, memo.notes[i].second, "pixel", address);
            }
            if (reported) {
                s.pixel_textures = memo.textures; // for the draw list
                if (slot_report) {
                    s.pixel_target_mask = memo.target_mask;
                    s.pixel_descriptors = memo.descriptors;
                }
            }
            ++s.pace_pixel_reused;
            return memo.variant;
        }
        // Not invalidated here: its answer still holds for its own key, and the second chance below
        // (same textures and samplers, other user data) compares against it.
    }
    const size_t uses_before = uses->size();
    const size_t trace_before = tracing ? s.textures.DrawTextures().size() : 0;
    u64 mark = Tick(s);
    const auto part = [&](u32 n) { // gpu_times: the time since the last call goes to part n
        const u64 now = Tick(s);
        s.pixel_ticks[n] += now - mark;
        mark = now;
    };
    s.pixel_resources = &program.info.resources; // what the program reads (TouchProgram)
    const u32* user_data = &s.sh[Pm4::kShPgmLoPs + 4];
    std::vector<Gcn::TextureWords>& textures = s.pixel_textures; // kept from draw to draw: no allocation
    std::vector<Gcn::SamplerWords>& samplers = s.pixel_samplers;
    if (!Gcn::ReadResources(program.info.resources, user_data, &textures, &samplers, nullptr,
                            (tracing || slot_report) ? &s.pixel_descriptors : nullptr)) {
        static std::set<u64> said; // once a program: the draw is left out, and the report must say why
        if (said.size() < 64 && said.insert(address).second) {
            LOG_WARN(kLog, "pixel program %#llx: its textures and samplers could not be read through the draw's "
                           "user data (a pointer outside the game's memory): its draws are left out",
                     address);
        }
        return nullptr;
    }
    part(0);
    // gpu_pixel_memo_textures: the user data differ from the draw before (often only a pointer to
    // per-object constants) but the program reads the same textures and samplers through them, with
    // the same registers, pictures and pass: everything PixelFor works out from here on is the same.
    static const bool memo_textures = Config::Get().gpu_pixel_memo_textures;
    if (memo_on && memo_textures && memo.valid && memo.revision == program.revision && memo.frame == s.frame &&
        memo.submission == s.submission && memo.pass == s.pass && memo.changes == s.target_changes &&
        memo.parameters == vertex.parameters && memo.colours == scope.colours &&
        memo.structure == s.textures.Structure() && memo.bias == s.sampler_bias && memo.textures.size() == textures.size() &&
        memo.samplers.size() == samplers.size() &&
        std::memcmp(memo.inputs, &s.ctx[0x191], sizeof(memo.inputs)) == 0 &&
        (textures.empty() ||
         std::memcmp(memo.textures.data(), textures.data(), textures.size() * sizeof(Gcn::TextureWords)) == 0) &&
        (samplers.empty() ||
         std::memcmp(memo.samplers.data(), samplers.data(), samplers.size() * sizeof(Gcn::SamplerWords)) == 0) &&
        memo.variant->state.load(std::memory_order_acquire) == kTranslated) {
        bool same = true;
        for (size_t i = 0; same && i < std::size(PixelMemo::kRegisters); ++i) {
            same = memo.registers[i] == s.ctx[PixelMemo::kRegisters[i]];
        }
        if (same) {
            std::memcpy(constants->pixel_user_data, user_data, sizeof(constants->pixel_user_data));
            std::memcpy(constants->texture_slot, memo.texture_slot, sizeof(memo.texture_slot));
            std::memcpy(constants->sampler_slot, memo.sampler_slot, sizeof(memo.sampler_slot));
            uses->insert(uses->end(), memo.uses.begin(), memo.uses.end());
            if (tracing) {
                for (auto& binding : memo.trace) {
                    binding.descriptor = s.pixel_descriptors[binding.binding];
                }
                s.textures.UseDrawTextures(memo.trace);
            }
            std::memcpy(memo.user_data, user_data, sizeof(memo.user_data)); // the next draw compares with these
            for (size_t i = 0; reported && i < memo.notes.size(); ++i) {
                NoteStandIn(s, memo.notes[i].first, memo.notes[i].second, "pixel", address);
            }
            ++s.pace_pixel_reused;
            if (slot_report) {
                s.pixel_target_mask = memo.target_mask;
                memo.descriptors = s.pixel_descriptors;
            }
            ++s.pace_pixel_same_textures;
            return memo.variant;
        }
    }
    // gpu_wide_memo: an answer kept from any earlier draw with the same question.
    const u32 wide_mode = pixel_stores || (reported && !slot_report) ? 0 : WideMode();
    WideKeyBuf wide_key;
    const u64 wide_hash = wide_mode != 0 && textures.size() <= kWideTextures && samplers.size() <= kWideSamplers
                              ? WideKeyOf(s, program.revision, s.sampler_bias, vertex.parameters, program.info.attributes, scope,
                                          textures, samplers, &wide_key)
                              : 0;
    const WideAnswer* wide_hit = wide_hash != 0 ? WideFind(s, wide_hash, wide_key, scope) : nullptr;
    if (wide_hit != nullptr && wide_mode == 1) {
        s.pixel_resources = wide_hit->resources;
        s.pixel_target_mask = wide_hit->target_mask;
        std::memcpy(constants->pixel_user_data, user_data, sizeof(constants->pixel_user_data));
        std::memcpy(constants->texture_slot, wide_hit->texture_slot, sizeof(wide_hit->texture_slot));
        std::memcpy(constants->sampler_slot, wide_hit->sampler_slot, sizeof(wide_hit->sampler_slot));
        uses->insert(uses->end(), wide_hit->uses, wide_hit->uses + wide_hit->use_count);
        if (memo_on) { // the draw after this one may ask the same: as the long way leaves it
            memo.valid = true;
            memo.revision = program.revision;
            memo.frame = s.frame;
            memo.submission = s.submission;
            memo.pass = s.pass;
            memo.changes = s.target_changes;
            memo.structure = s.textures.Structure();
            memo.bias = s.sampler_bias;
            memo.parameters = vertex.parameters;
            memo.colours = scope.colours;
            std::memcpy(memo.user_data, user_data, sizeof(memo.user_data));
            std::memcpy(memo.inputs, &s.ctx[0x191], sizeof(memo.inputs));
            for (size_t i = 0; i < std::size(PixelMemo::kRegisters); ++i) {
                memo.registers[i] = s.ctx[PixelMemo::kRegisters[i]];
            }
            memo.variant = wide_hit->variant;
            memo.resources = wide_hit->resources;
            std::memcpy(memo.texture_slot, wide_hit->texture_slot, sizeof(memo.texture_slot));
            std::memcpy(memo.sampler_slot, wide_hit->sampler_slot, sizeof(memo.sampler_slot));
            memo.uses.assign(wide_hit->uses, wide_hit->uses + wide_hit->use_count);
            memo.textures = textures;
            if (slot_report) {
                memo.target_mask = s.pixel_target_mask;
                memo.descriptors = s.pixel_descriptors;
            }
            memo.samplers = samplers;
            memo.notes.clear();
        }
        return wide_hit->variant;
    }
    bool wide_ambiguous = false; // a picture read depends on which one at its address was drawn last
    memo.valid = false; // the answer worked out below takes its place
    notes.clear();
    Gcn::PixelSetup setup{};
    u64 key = 0xCBF29CE484222325ull;
    if (pixel_stores) {
        setup.pixel_stores = true;
        key = Mix(key, 1);
    }
    u32 needed = 0; // vertex parameters the program reads
    for (u32 n = 0; n < 32; ++n) {
        if ((program.info.attributes & (1u << n)) != 0) {
            setup.input_control[n] = Gcn::PixelInputControl(s.ctx[0x191 + n], true);
            key = Mix(key, setup.input_control[n] | (static_cast<u64>(n) << 32));
            if ((setup.input_control[n] & 0x20) == 0) {
                needed |= 1u << (setup.input_control[n] & 0x1F);
            }
        }
    }
    setup.input_layout = s.ctx[0x1B4] != 0 ? s.ctx[0x1B4] : s.ctx[0x1B3];
    setup.export_formats = s.ctx[0x1C5];
    for (u32 n = 0; n < kMaxTargets; ++n) {
        if (scope.colours[n] != nullptr) {
            setup.targets |= 1u << n;
        }
    }
    for (size_t i = 0; i < samplers.size() && i < 32; ++i) {
        setup.sampler_degamma |= ((samplers[i].w[0] >> 20) & 1) << i; // the sampler's "force degamma" bit
    }
    // Depth control of the shader stage (0x203): bits 0..2 the program exports depth or stencil
    // values, 6 it may kill pixels, 7..8 it changes the coverage. With none of them (and no alpha
    // to coverage, 0x2DC bit 0) nothing the program does can change the depth and stencil tests.
    setup.early_tests = (s.ctx[0x203] & 0x1C7) == 0 && (s.ctx[0x2DC] & 1) == 0 ? 1 : 0;
    key = Mix(Mix(Mix(Mix(key, setup.input_layout), setup.export_formats), setup.targets), setup.sampler_degamma);
    key = Mix(key, setup.early_tests);
    // Two-colour blending: only with one colour target (what the card allows), the first.
    setup.dual_source = s.g->dual_source_blend && setup.targets == 1 &&
                                TwoColourBlend(s.ctx[0x1E0])
                            ? 1
                            : 0;
    if (setup.dual_source == 0 && TwoColourBlend(s.ctx[0x1E0]) && !s.dual_source_warned) {
        s.dual_source_warned = true;
        LOG_WARN(kLog, "frame %llu: a draw blends with the pixel program's second colour (blend control %#x) but "
                       "that cannot be done here (colour targets %#x): its second colour counts as zero",
                 s.frame, s.ctx[0x1E0], setup.targets);
    }
    if (setup.dual_source != 0 && !s.dual_source_noted) {
        s.dual_source_noted = true;
        LOG_INFO(kLog, "frame %llu: two-colour blending in use (blend control %#x, pixel program %#llx)", s.frame,
                 s.ctx[0x1E0], address);
    }
    key = Mix(key, setup.dual_source);
    setup.whole_attributes = 1;
    key = Mix(key, setup.whole_attributes);
    setup.linear_attributes = 1;
    key = Mix(key, setup.linear_attributes);
    if (Config::Get().gpu_debug_ps == address) { // test runs: see what the program is handed, or computes
        if (Config::Get().gpu_debug_reg < 254) {
            setup.debug_register = Config::Get().gpu_debug_reg + 1;
            setup.debug_at = Config::Get().gpu_debug_at != 0 ? Config::Get().gpu_debug_at + 1 : 0;
            setup.debug_end_register = Config::Get().gpu_debug_end < 254 ? Config::Get().gpu_debug_end + 1 : 0;
        } else if ((program.info.attributes & (1u << (Config::Get().gpu_debug_attr & 31))) != 0) {
            setup.debug_attribute = (Config::Get().gpu_debug_attr & 31) + 1;
        }
    }
    key = Mix(Mix(Mix(Mix(key, setup.debug_attribute), setup.debug_register), setup.debug_at), setup.debug_end_register);
    struct Found {
        Target* target;
        u32 aspect;
        Textures::Shape shape;
    };
    Found found_targets[Gcn::kMaxProgramTextures] = {};
    s.pixel_target_mask = 0;
    for (size_t i = 0; i < textures.size(); ++i) {
        Found& f = found_targets[i];
        f.shape = Textures::ShapeOf(textures[i]);
        bool ambiguous = false;
        f.target = FindTarget(s, f.shape, &f.aspect, &ambiguous);
        if (slot_report && f.target != nullptr) {
            s.pixel_target_mask |= 1u << i;
        }
        wide_ambiguous = wide_ambiguous || ambiguous;
        setup.texture_kind[i] = f.target == nullptr            ? Textures::Kind(textures[i])
                                : f.aspect == kAspectStencil ? Gcn::kTextureUint
                                : f.shape.type == 13          ? Gcn::kTextureArray
                                                              : Gcn::kTexture2D;
        const bool zeroed = Config::Get().gpu_zero_texture != 0 && f.shape.address == Config::Get().gpu_zero_texture;
        if (zeroed) {
            setup.texture_kind[i] = Gcn::kTextureNone; // test runs: what this texture brings to the picture
        }
        key = Mix(key, setup.texture_kind[i]);
        if (setup.texture_kind[i] == Gcn::kTextureNone && !zeroed) {
            if (slot_report) {
                NoteMalformedTexture(s, "ps", 1, address, static_cast<u32>(i), program.info.resources,
                                     s.pixel_descriptors[i], textures[i]);
            }
            // Which program reads a texture that reads as zero, once an address; a program handed
            // words that are no texture brings thousands of addresses (24,945 lines in a session
            // of the owner's on 29/11/2026), so the list ends at 256.
            static std::set<u64> noted;
            if (noted.size() < 256 && noted.insert(f.shape.address).second) {
                LOG_WARN(kLog, "pixel program %#llx reads the texture at %#llx (%ux%u, type %u) as zero: it is "
                               "neither a picture drawn on the card nor one the texture cache can read",
                         address, f.shape.address, f.shape.width, f.shape.height, f.shape.type);
            }
        }
    }
    if ((vertex.parameters & needed) != needed) {
        static std::set<u64> said; // once a pair of programs
        if (said.size() < 64 && said.insert(Mix(address, vertex.parameters)).second) {
            LOG_WARN(kLog, "pixel program %#llx reads parameters %#llx that the vertex program before it does not "
                           "write (it writes %#llx): its draws with that vertex program are left out",
                     address, static_cast<unsigned long long>(needed), static_cast<unsigned long long>(vertex.parameters));
        }
        return nullptr; // the vertex program does not provide what this one reads
    }
    part(1);
    auto found = program.variants.find(key);
    if (found == program.variants.end()) {
        const bool debug = setup.debug_attribute != 0 || setup.debug_register != 0;
        PipelineList::PixelPart inputs;
        std::vector<u8> named_code;
        const bool identified = !pixel_stores && !debug && !Config::Get().shader_dump &&
                                NotePixelPart(s, inputs, address, setup, named_code);
        const u64 identity = identified ? PixelTranslationKeyOf(inputs) : 0;
        const auto [shared, added] = identity != 0 ? s.pixel_content.try_emplace(identity, nullptr)
                                                  : std::pair{s.pixel_content.end(), true};
        PixelVariant* const variant = added ? &s.pixel_variants.emplace_back() : shared->second;
        found = program.variants.emplace(key, variant).first;
        if (added) {
            if (identified) {
                shared->second = variant;
                variant->part = std::move(inputs);
                variant->recorded = true;
            }
            if (slot_report) {
                std::memcpy(variant->texture_kinds, setup.texture_kind, sizeof(variant->texture_kinds));
            }
            variant->dual_source = setup.dual_source != 0;
            variant->debug = debug;
            PixelVariant& fresh = *variant;
            const u64 record_key = Config::Get().gpu_shader_cache && TranslatorStamp() != 0 ? identity : 0;
            const auto translate = [&fresh, record_key](u64 program_address, const Gcn::PixelSetup& program_setup,
                                                        const std::vector<u8>& named,
                                                        const Gcn::CodeSnapshot* snapshot) {
                const auto images = snapshot != nullptr ? snapshot->Images() : std::vector<Gcn::CodeImage>{};
                const Gcn::CodeImage image{fresh.part.address, named.data(), fresh.part.bytes};
                if (fresh.recorded) {
                    Gcn::SetCodeImage(&image);
                } else if (!images.empty()) {
                    Gcn::SetCodeImage(&images.back());
                }
                Gcn::Translation translation =
                    Gcn::TranslatePixelProgram(fresh.recorded ? image.address : program_address, program_setup);
                Gcn::SetCodeImage(nullptr);
                fresh.spirv = std::move(translation.spirv);
                fresh.targets = translation.targets;
                fresh.stored = std::move(translation.stored);
                fresh.error = std::move(translation.error);
                fresh.flow_fallback = std::move(translation.flow_fallback);
                fresh.reads_textures = translation.reads_textures;
                fresh.instructions = translation.instructions;
                fresh.blocks = translation.blocks;
                if (translation.ok) {
                    KeepPixelTranslation(record_key, fresh); // for the next runs
                }
                fresh.state.store(translation.ok ? kTranslated : kNotTranslated, std::memory_order_release);
            };
            const u64 load_from = Tick(s);
            const bool loaded = LoadPixelTranslation(record_key, fresh);
            s.record_load_ticks += Tick(s) - load_from; // the hitch lines: time reading kept translations
            ++s.record_loads;
            if (loaded) {
                ++s.pixel_from_records;
            } else if (!pixel_stores && TranslateAhead()) {
                Gcn::CodeSnapshot code = fresh.recorded ? Gcn::CodeSnapshot{} : program.code;
                QueueTranslation(s, [translate, address, setup, named = std::move(named_code), code = std::move(code)] {
                    translate(address, setup, named, &code);
                });
            } else {
                LARGE_INTEGER start;
                QueryPerformanceCounter(&start);
                translate(address, setup, named_code, nullptr);
                s.translate_ms += MillisecondsSince(start);
            }
        }
    }
    // The outcome, noted once by the game's thread; while it is being translated, the variant
    // comes back as it is and the draw waits (PixelVariant::state).
    PixelVariant& variant = *found->second;
    const u8 state = variant.state.load(std::memory_order_acquire);
    if (state == kTranslating) {
        return &variant;
    }
    if (!variant.noted) {
        variant.noted = true;
        NoteFlow(address, variant.flow_fallback);
        if (state == kNotTranslated) {
            LOG_WARN(kLog, "pixel program at %#llx is not translated: %s", address, variant.error.c_str());
            DumpRefused("ps", address);
            ++s.pixel_failed;
        } else {
            ++s.pixel_translated;
            LOG_DEBUG(kLog, "pixel program %#llx: %u instructions, %u block(s), %zu words of SPIR-V, "
                            "%zu texture(s), %zu sampler(s), colour targets %#x%s",
                      address, variant.instructions, variant.blocks, variant.spirv.size(), textures.size(),
                      samplers.size(), variant.targets,
                      variant.reads_textures ? ", some texture reads give zero" : "");
            if (Config::Get().shader_dump) {
                DumpShader("ps", address, key, variant.spirv);
                DumpCode("gcn", "ps", address);
            }
        }
    }
    if (state != kTranslated) {
        return nullptr;
    }
    part(2);
    std::memcpy(constants->pixel_user_data, user_data, sizeof(constants->pixel_user_data));
    const bool signature = Config::Get().button_icons_find && Config::Get().button_icons_find_all;
    if (signature && textures.empty()) {
        s.frame_signature.emplace_back(address, 0);
    }
    bool retry_binding = false;
    for (size_t i = 0; i < textures.size(); ++i) {
        if (pixel_stores && std::find(variant.stored.begin(), variant.stored.end(), i) != variant.stored.end() &&
            std::none_of(program.info.uses.begin(), program.info.uses.end(), [i](const Gcn::ImageUse& use) {
                return use.texture == static_cast<s16>(i) && (use.how & Gcn::kUseStore) == 0;
            })) {
            continue; // a write-only image is bound in set 2
        }
        const Found& f = found_targets[i];
        if (signature) {
            u64 at = 0, bytes = 0;
            if (f.target != nullptr) {
                at = f.target->address;
            } else {
                s.textures.Where(textures[i], &at, &bytes);
            }
            s.frame_signature.emplace_back(address, at);
        }
        u32 slot = 0;
        bool waits = false;
        if (f.target != nullptr) {
            bool drawn = false;
            for (u32 n = 0; n < kMaxTargets; ++n) {
                drawn = drawn || scope.colours[n] == f.target;
            }
            Target* source = f.target;
            const bool in_place = drawn && FeedbackLoop(s, *f.target);
            if (drawn && !in_place) {
                if (f.target->copy == nullptr) {
                    auto copy = std::make_unique<Target>();
                    copy->address = f.target->address;
                    copy->width = f.target->width;
                    copy->height = f.target->height;
                    copy->layers = f.target->layers;
                    copy->format = f.target->format;
                    copy->swap = f.target->swap;
                    if (!CreateTargetImage(s, copy.get())) {
                        return nullptr;
                    }
                    f.target->copy = std::move(copy);
                }
                source = f.target->copy.get();
            }
            slot = TargetSlot(s, *source, f.shape, f.aspect, in_place);
            uses->push_back(TextureUse{f.target, drawn});
        } else {
            slot = TextureSlot(s, textures[i], setup.texture_kind[i] != Gcn::kTextureNone, true,
                               tracing ? s.pixel_descriptors[i] : 0, static_cast<u32>(i));
            NoteTextureUse(s, textures[i]);
            if (slot == Textures::Cache::kWaiting) {
                *textures_waiting = true; // a helper puts its pixels in order: the draw waits
                slot = 0;
                waits = true;
            }
        }
        constants->texture_slot[i] = static_cast<u16>(slot);
        // A missing target view or a supported texture can become available before the next draw.
        retry_binding = retry_binding || (slot == 0 && setup.texture_kind[i] != Gcn::kTextureNone);
        if (slot == 0 && (!waits || reported)) {
            const Textures::Shape shape = f.target != nullptr ? f.shape : Textures::ShapeOf(textures[i]);
            const char* why = waits                                         ? kWhyWaiting
                              : f.target != nullptr                         ? kWhyView
                              : setup.texture_kind[i] == Gcn::kTextureNone ? kWhyKind
                                                                            : kWhyRoom;
            NoteStandIn(s, shape, why, "pixel", address);
            if (reported && notes.size() < 16) {
                notes.emplace_back(shape, why);
            }
        }
    }
    part(3);
    for (size_t i = 0; i < samplers.size(); ++i) {
        const bool compare = program.info.resources.samplers[i].compare != 0;
        u32 slot = s.textures.KnownSamplerSlot(samplers[i], compare, s.sampler_bias);
        if (slot == Textures::Cache::kUnknownSampler) {
            Flush(s, 2);
            slot = s.textures.SamplerSlot(samplers[i], compare, s.sampler_bias);
        }
        constants->sampler_slot[i] = static_cast<u8>(slot);
    }
    part(4);
    if (memo_on && !*textures_waiting && !retry_binding) { // the next draw can reuse this answer
        memo.valid = true;
        memo.revision = program.revision;
        memo.frame = s.frame;
        memo.submission = s.submission;
        memo.pass = s.pass;
        memo.changes = s.target_changes;
        memo.structure = s.textures.Structure();
        memo.bias = s.sampler_bias;
        memo.parameters = vertex.parameters;
        memo.colours = scope.colours;
        std::memcpy(memo.user_data, user_data, sizeof(memo.user_data));
        std::memcpy(memo.inputs, &s.ctx[0x191], sizeof(memo.inputs));
        for (size_t i = 0; i < std::size(PixelMemo::kRegisters); ++i) {
            memo.registers[i] = s.ctx[PixelMemo::kRegisters[i]];
        }
        memo.variant = found->second;
        memo.resources = &program.info.resources;
        std::memcpy(memo.texture_slot, constants->texture_slot, sizeof(memo.texture_slot));
        std::memcpy(memo.sampler_slot, constants->sampler_slot, sizeof(memo.sampler_slot));
        memo.uses.assign(uses->begin() + static_cast<std::ptrdiff_t>(uses_before), uses->end());
        if (tracing) {
            const auto bindings = s.textures.DrawTextures().subspan(trace_before);
            memo.trace.assign(bindings.begin(), bindings.end());
        }
        memo.textures = textures;
        if (slot_report) {
            memo.target_mask = s.pixel_target_mask;
            memo.descriptors = s.pixel_descriptors;
        }
        memo.samplers = samplers;
        memo.notes = notes;
    }
    if (wide_hit != nullptr) { // gpu_wide_memo=2: the kept answer against the long way's
        WideMemo& wide = GetWide();
        bool same = wide_hit->variant == found->second && wide_hit->resources == &program.info.resources &&
                    std::memcmp(wide_hit->texture_slot, constants->texture_slot, sizeof(wide_hit->texture_slot)) == 0 &&
                    std::memcmp(wide_hit->sampler_slot, constants->sampler_slot, sizeof(wide_hit->sampler_slot)) == 0 &&
                    wide_hit->use_count == uses->size() - uses_before && !*textures_waiting;
        for (u32 i = 0; same && i < wide_hit->use_count; ++i) {
            same = wide_hit->uses[i].target == (*uses)[uses_before + i].target &&
                   wide_hit->uses[i].while_drawn == (*uses)[uses_before + i].while_drawn;
        }
        ++(same ? wide.check_same : wide.check_differ);
        if (!same && wide.logged < 40) {
            ++wide.logged;
            u32 first = 0;
            while (first < Gcn::kMaxProgramTextures && wide_hit->texture_slot[first] == constants->texture_slot[first]) {
                ++first;
            }
            LOG_INFO(kLog, "gpu_wide_memo check: frame %llu, pass %u, pixel program %#llx: the kept answer differs "
                           "(variant %s, texture %u: kept %u, now %u; samplers %s; pictures read %u kept, %zu now)",
                     s.frame, s.pass_number, address, wide_hit->variant == found->second ? "same" : "other", first,
                     first < Gcn::kMaxProgramTextures ? wide_hit->texture_slot[first] : 0u,
                     first < Gcn::kMaxProgramTextures ? constants->texture_slot[first] : 0u,
                     std::memcmp(wide_hit->sampler_slot, constants->sampler_slot, sizeof(wide_hit->sampler_slot)) == 0
                         ? "same" : "other",
                     wide_hit->use_count, uses->size() - uses_before);
        }
    } else if (wide_hash != 0 && !*textures_waiting && !wide_ambiguous && notes.empty() &&
               uses->size() - uses_before <= kWideTextures) {
        // Kept for later draws: only when every texture read is a picture or a texture steady on the card.
        WideMemo& wide = GetWide();
        const u32 at = static_cast<u32>(wide_hash % kWideSlots);
        wide.tags[at] = 0; // its place is rewritten: nothing kept there until it is whole
        WideAnswer& a = wide.slots[at];
        a.key_words = wide_key.words;
        std::memcpy(a.key, wide_key.w, 4ull * wide_key.words);
        a.entry_count = 0;
        a.changes = s.target_changes;
        a.structure = s.textures.Structure();
        a.target_mask = s.pixel_target_mask;
        a.variant = found->second;
        a.resources = &program.info.resources;
        std::memcpy(a.texture_slot, constants->texture_slot, sizeof(a.texture_slot));
        std::memcpy(a.sampler_slot, constants->sampler_slot, sizeof(a.sampler_slot));
        a.use_count = static_cast<u32>(uses->size() - uses_before);
        for (u32 i = 0; i < a.use_count; ++i) {
            a.uses[i] = (*uses)[uses_before + i];
            a.in_place[i] = a.uses[i].while_drawn && FeedbackLoop(s, *a.uses[i].target);
        }
        bool keep = true;
        for (size_t i = 0; keep && i < textures.size(); ++i) {
            if (found_targets[i].target != nullptr) {
                continue;
            }
            if (constants->texture_slot[i] == 0) {
                keep = false; // the stand-in
                break;
            }
            const void* entry = s.textures.EntryOf(textures[i]);
            keep = entry != nullptr && s.textures.SteadyNow(entry, constants->texture_slot[i]);
            a.entries[a.entry_count] = entry;
            a.entry_slots[a.entry_count++] = constants->texture_slot[i];
        }
        for (size_t i = 0; keep && i < textures.size(); ++i) {
            keep = found_targets[i].target == nullptr || constants->texture_slot[i] != 0;
        }
        if (keep && a.structure == s.textures.Structure()) {
            wide.tags[at] = wide_hash;
            ++wide.stores;
        }
    }
    return found->second;
}

// Where the textures and samplers sit that the draw's vertex program reads (VertexFor left them
// in the state): as PixelFor does for the pixel program's.
void VertexTextureSlots(State& s, Gcn::ShaderConstants* constants, std::vector<TextureUse>* uses,
                        bool* textures_waiting) {
    if (s.vertex_texture_count == 0) {
        return;
    }
    ++s.vertex_texture_draws;
    for (u32 i = 0; i < s.vertex_texture_count; ++i) {
        const State::VertexTexture& f = s.vertex_found[i];
        u32 slot = 0;
        bool waits = false;
        if (f.kind == Gcn::kTextureNone) {
            continue;
        }
        if (f.target != nullptr) {
            slot = TargetSlot(s, *f.target, f.shape, f.aspect, false);
            uses->push_back(TextureUse{f.target, false});
        } else {
            slot = TextureSlot(s, s.vertex_textures[i], true, true,
                               Config::Get().texture_timeline ? s.vertex_descriptors[i] : 0);
            NoteTextureUse(s, s.vertex_textures[i]);
            if (slot == Textures::Cache::kWaiting) {
                *textures_waiting = true; // a helper puts its pixels in order: the draw waits
                slot = 0;
                waits = true;
                if (s.frame == s.moment_frame) {
                    NoteStandIn(s, Textures::ShapeOf(s.vertex_textures[i]), kWhyWaiting, "vertex", 0);
                }
            }
        }
        if (slot == 0 && !waits) {
            NoteStandIn(s, f.target != nullptr ? f.shape : Textures::ShapeOf(s.vertex_textures[i]),
                        f.target != nullptr ? kWhyView : kWhyRoom, "vertex", 0);
        }
        constants->vertex_texture_slot[i] = static_cast<u16>(slot);
    }
    for (size_t i = 0; i < s.vertex_samplers.size() && i < Gcn::kMaxVertexSamplers; ++i) {
        u32 slot = s.textures.KnownSamplerSlot(s.vertex_samplers[i], false);
        if (slot == Textures::Cache::kUnknownSampler) {
            Flush(s, 2);
            slot = s.textures.SamplerSlot(s.vertex_samplers[i], false);
        }
        constants->vertex_sampler_slot[i] = static_cast<u8>(slot);
    }
}

// The material passes: full-size, with a depth picture and three or more colour pictures.
bool IsScenePass(const State& s) {
    if ((s.ctx[0x00D] & 0xFFFF) != 1920 || (s.ctx[0x00D] >> 16) != 1080 || (s.ctx[0x010] & 3) == 0) {
        return false;
    }
    u32 targets = 0;
    for (u32 n = 0; n < 8; ++n) {
        if (((s.ctx[0x08E] >> (4 * n)) & 0xF) != 0 && s.ctx[0x318 + 15 * n] != 0) {
            ++targets;
        }
    }
    return targets >= 3;
}

// The part of a picture of the given size the game's scissors leave. A pair of registers nothing
// has written (zero) cuts nothing.
VkRect2D ScissorOf(const State& s, u32 width, u32 height) {
    s32 x0 = 0, y0 = 0, x1 = static_cast<s32>(width), y1 = static_cast<s32>(height);
    // The window offset (0x080) moves the window, generic and viewport scissors, unless the
    // scissor's own bit 31 says not to.
    const s32 offset_x = static_cast<s16>(s.ctx[0x080] & 0xFFFF), offset_y = static_cast<s16>(s.ctx[0x080] >> 16);
    const auto cut = [&](u32 top_left, u32 bottom_right, bool moved) {
        if (bottom_right == 0) {
            return;
        }
        const bool offset = moved && (top_left >> 31) == 0;
        const s32 dx = offset ? offset_x : 0, dy = offset ? offset_y : 0;
        const s32 left = static_cast<s32>(top_left & 0x7FFF) + dx, top = static_cast<s32>((top_left >> 16) & 0x7FFF) + dy;
        const s32 right = static_cast<s32>(bottom_right & 0x7FFF) + dx;
        const s32 bottom = static_cast<s32>((bottom_right >> 16) & 0x7FFF) + dy;
        x0 = left > x0 ? left : x0;
        y0 = top > y0 ? top : y0;
        x1 = right < x1 ? right : x1;
        y1 = bottom < y1 ? bottom : y1;
    };
    cut(s.ctx[0x00C], s.ctx[0x00D], false); // the screen scissor
    cut(s.ctx[0x081], s.ctx[0x082], true); // the window scissor: the menus cut their lists with it
    cut(s.ctx[0x090], s.ctx[0x091], true); // the generic scissor
    cut(s.ctx[0x094], s.ctx[0x095], true); // the first viewport's
    if (x1 < x0) {
        x1 = x0;
    }
    if (y1 < y0) {
        y1 = y0;
    }
    return VkRect2D{{x0, y0}, {static_cast<u32>(x1 - x0), static_cast<u32>(y1 - y0)}};
}

VkStencilOp StencilOperation(u32 operation) {
    switch (operation) {
    case 1: return VK_STENCIL_OP_ZERO;
    case 2:
    case 3:
    case 4: return VK_STENCIL_OP_REPLACE;
    case 5: return VK_STENCIL_OP_INCREMENT_AND_CLAMP;
    case 6: return VK_STENCIL_OP_DECREMENT_AND_CLAMP;
    case 7: return VK_STENCIL_OP_INVERT;
    case 8: return VK_STENCIL_OP_INCREMENT_AND_WRAP;
    case 9: return VK_STENCIL_OP_DECREMENT_AND_WRAP;
    default: return VK_STENCIL_OP_KEEP; // 0, and the bitwise ones (not provided)
    }
}

// The state of a draw that the pipeline leaves open, from the registers.
void SetDrawState(State& s, const Scope& scope) {
    const VkCommandBuffer c = s.commands; // the notes below are for it (NoteCommand)
    const u32 control = scope.depth != nullptr ? s.ctx[0x200] : 0;
    const bool writable = !scope.depth_read_only;
    // Everything set below comes from these words: with the same ones as the last draw of the
    // batch, nothing has to be set again.
    const u32 now[16] = {control,       writable ? 1u : 0u, s.ctx[0x10B], s.ctx[0x10C], s.ctx[0x10D], s.ctx[0x205],
                         s.ctx[0x2E1],  s.ctx[0x2DF],       s.ctx[0x2E0], s.ctx[0x105], s.ctx[0x106], s.ctx[0x107],
                         s.ctx[0x108],  s.ctx[0x008],       s.ctx[0x009], s.scope_feedback ? 1u : 0u};
    if (s.state_is_set && std::memcmp(now, s.set_state, sizeof(now)) == 0) {
        return;
    }
    std::memcpy(s.set_state, now, sizeof(now));
    // Of the calls below, only those whose values differ from what this command buffer last set
    // are made (a draw usually changes one or two of them); a new command buffer sets them all.
    const bool all = !s.state_is_set;
    s.state_is_set = true;
    ++s.pace_state_sets;
    const auto differs = [&](u32 n, u32 a, u32 b = 0, u32 d = 0) {
        u32* const last = &s.set_values[n];
        if (!all && last[0] == a && last[1] == b && last[2] == d) {
            return false;
        }
        last[0] = a;
        last[1] = b;
        last[2] = d;
        ++s.pace_state_calls;
        return true;
    };
    const u32 depth_test = (control >> 1) & 1, depth_write = writable ? (control >> 2) & 1 : 0;
    const u32 depth_compare = (control >> 4) & 7; // same numbering
    if (differs(kSetDepthTest, depth_test)) {
        NoteCommand(c, kRecDepthTest, depth_test);
    }
    if (differs(kSetDepthWrite, depth_write)) {
        NoteCommand(c, kRecDepthWrite, depth_write);
    }
    if (differs(kSetDepthCompare, depth_compare)) {
        NoteCommand(c, kRecDepthCompare, static_cast<VkCompareOp>(depth_compare));
    }
    if (differs(kSetStencilTest, control & 1)) {
        NoteCommand(c, kRecStencilTest, control & 1);
    }
    const u32 operations = s.ctx[0x10B];
    const bool two_sided = ((control >> 7) & 1) != 0;
    for (u32 face = 0; face < 2; ++face) {
        const bool back = face == 1 && two_sided;
        const u32 shift = back ? 12 : 0;
        const u32 values = s.ctx[back ? 0x10D : 0x10C];
        const u32 fail = (operations >> shift) & 0xF, pass = (operations >> (shift + 4)) & 0xF;
        const u32 depth_fail = (operations >> (shift + 8)) & 0xF;
        const u32 compare = (control >> (back ? 20 : 8)) & 7;
        const VkStencilFaceFlags which = face == 0 ? VK_STENCIL_FACE_FRONT_BIT : VK_STENCIL_FACE_BACK_BIT;
        const u32 base = face == 0 ? kSetFrontStencil : kSetBackStencil;
        if (differs(base, fail | (pass << 4) | (depth_fail << 8) | (compare << 12))) {
            NoteCommand(c, kRecStencilOp, RecStencilOp{which, StencilOperation(fail), StencilOperation(pass),
                                                     StencilOperation(depth_fail), static_cast<VkCompareOp>(compare)});
        }
        const u32 compare_mask = (values >> 8) & 0xFF, write_mask = writable ? (values >> 16) & 0xFF : 0;
        if (differs(base + 3, compare_mask)) {
            NoteCommand(c, kRecStencilCompareMask, RecStencilValue{which, compare_mask});
        }
        if (differs(base + 6, write_mask)) {
            NoteCommand(c, kRecStencilWriteMask, RecStencilValue{which, write_mask});
        }
        // The GPU has one value for the test and one for "replace"; Vulkan has one for both.
        const bool writes_other = fail == 4 || pass == 4 || depth_fail == 4;
        const u32 reference = writes_other ? values >> 24 : values & 0xFF;
        if (differs(base + 9, reference)) {
            NoteCommand(c, kRecStencilReference, RecStencilValue{which, reference});
        }
    }
    const u32 polygon = s.ctx[0x205];
    if (differs(kSetCull, polygon & 3)) {
        NoteCommand(c, kRecCull, polygon & 3); // same bits: front, back
    }
    if (differs(kSetFrontFace, (polygon >> 2) & 1)) {
        NoteCommand(c, kRecFrontFace, ((polygon >> 2) & 1) != 0 ? VK_FRONT_FACE_CLOCKWISE : VK_FRONT_FACE_COUNTER_CLOCKWISE);
    }
    // DLSS's motion pass (DrawOne, motion_depth_bias): its object draws toward the camera by one
    // pixel's depth step (slope factor 1) and a few steps of the format, whatever the game asked.
    // The values noted for `differs` are ones no register holds, so the game's own come back after.
    const s8 motion_bias = s.motion_depth_bias;
    const u32 bias_on = motion_bias != 0 || ((polygon >> 11) & 3) != 0 ? 1 : 0;
    if (differs(kSetDepthBiasOn, bias_on)) {
        NoteCommand(c, kRecDepthBiasOn, bias_on != 0 ? 1u : 0u);
    }
    if (motion_bias != 0) {
        if (differs(kSetDepthBias, 0xFFFFFFFFu, 0xFFFFFFFFu, motion_bias > 0 ? 1u : 2u)) {
            const float sign = motion_bias > 0 ? 1.0f : -1.0f;
            NoteCommand(c, kRecDepthBias, std::array<float, 3>{4.0f * sign, 0.0f, 1.0f * sign});
        }
    } else if (differs(kSetDepthBias, s.ctx[0x2E1], s.ctx[0x2DF], s.ctx[0x2E0])) {
        NoteCommand(c, kRecDepthBias, std::array<float, 3>{F(s.ctx[0x2E1]), F(s.ctx[0x2DF]), F(s.ctx[0x2E0]) / 16.0f});
    }
    if (bias_on != 0) { // each set of depth offset registers the game uses, once
        static std::set<std::array<u32, 6>> seen;
        const std::array<u32, 6> key{s.ctx[0x2DE], s.ctx[0x2DF], s.ctx[0x2E0], s.ctx[0x2E1], s.ctx[0x010] & 3,
                                     (polygon >> 11) & 7};
        if (seen.size() < 48 && seen.insert(key).second) {
            LOG_INFO(kLog, "depth offset in use: format control %#x, clamp %g, slope scale %g (in 1/16), constant %g, "
                           "back scale %g, back constant %g, depth format %u, enable bits %#x, frame %llu",
                     s.ctx[0x2DE], F(s.ctx[0x2DF]), F(s.ctx[0x2E0]), F(s.ctx[0x2E1]), F(s.ctx[0x2E2]), F(s.ctx[0x2E3]),
                     s.ctx[0x010] & 3, (polygon >> 11) & 7, s.frame);
        }
    }
    const bool blend_first = differs(kSetBlendConstants, s.ctx[0x105], s.ctx[0x106], s.ctx[0x107]);
    const bool blend_last = differs(kSetBlendConstants + 3, s.ctx[0x108]); // both keep what they see
    if (blend_first || blend_last) {
        const float constant[4] = {F(s.ctx[0x105]), F(s.ctx[0x106]), F(s.ctx[0x107]), F(s.ctx[0x108])};
        NoteCommand(c, kRecBlendConstants, std::array<float, 4>{constant[0], constant[1], constant[2], constant[3]});
    }
    if (s.g->feedback_loop && differs(kSetFeedback, s.scope_feedback ? 1 : 0)) {
        NoteCommand(c, kRecFeedback, static_cast<VkImageAspectFlags>(s.scope_feedback ? VK_IMAGE_ASPECT_COLOR_BIT
                                                                                       : VK_IMAGE_ASPECT_NONE));
    }
    if (s.g->depth_bounds) {
        if (differs(kSetDepthBoundsOn, (control >> 3) & 1)) {
            NoteCommand(c, kRecDepthBoundsOn, (control >> 3) & 1);
        }
        if (differs(kSetDepthBounds, s.ctx[0x008], s.ctx[0x009])) {
            const auto unit = [](float value) { return !(value > 0.0f) ? 0.0f : value > 1.0f ? 1.0f : value; };
            NoteCommand(c, kRecDepthBounds, std::array<float, 2>{unit(F(s.ctx[0x008])), unit(F(s.ctx[0x009]))});
        }
    }
}

// The frame a per-frame tool looks at: the one its setting names, or, with gpu_frame_at, the first
// whole frame after that second of the run (the setting then only switches the tool on).
u64 Chosen(const State& s, u32 named) {
    return named == 0 ? 0 : Config::Get().gpu_frame_at != 0 ? s.timed_frame : named;
}

// Copies a picture into its stand-by copy, which is then read as a texture.
void CopyForReading(State& s, Target& from, Target& to) {
    ++g_frame_read_copies;
    if (s.frame == Chosen(s, Config::Get().gpu_trace)) {
        LOG_INFO(kLog, "trace: pass %u reads the picture at %#llx (%ux%u, Vulkan format %d) while drawing into it: "
                       "copied first", s.pass_number, from.address, from.width, from.height,
                 static_cast<int>(from.format));
    }
    EndScope(s);
    ClearFresh(Direct(s), from);
    to.fresh = false;
    MoveTo(Direct(s), from, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    MoveTo(Direct(s), to, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, false);
    VkImageCopy region{};
    region.srcSubresource = VkImageSubresourceLayers{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, from.layers};
    region.dstSubresource = region.srcSubresource;
    region.extent = VkExtent3D{from.width, from.height, 1};
    Vk::vkCmdCopyImage(Direct(s), from.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, to.image,
                       VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
    MoveTo(Direct(s), to, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
}

void DrawOne(State& s, u64 index_address, u32 index_count, u32 moment_draw = 0);

struct PixelStoreDraw {
    Target* picture = nullptr;
    bool reads_own_picture = false;
    VkDescriptorSet written_set = VK_NULL_HANDLE;
    std::vector<std::pair<u64, u64>> ranges;
};

bool PreparePixelStores(State& s, const PixelVariant& pixel, Gcn::ShaderConstants& constants,
                        PixelStoreDraw& store);
std::vector<std::pair<u64, u64>> WrittenRanges(const State& s, const std::vector<std::array<u32, 4>>& written_buffers);


// gpu_probe: copies one pixel of every picture the pass draws into to the probe buffer, to be
// logged when the frame is shown. `draw` is 0 when the pass ends, or the number of the draw just
// recorded (gpu_trace_pass looks after every draw of its pass).
void ProbePass(State& s, u32 draw) {
    const u64 first = Chosen(s, Config::Get().gpu_trace);
    const u64 frames = std::max(1u, Config::Get().gpu_probe_frames); // gpu_probe_frames: that many in a row
    // F8 (moment_report): the reported frame is probed too, at the middle of the screen unless
    // gpu_probe_x says where, at the end of each pass: the player aims the middle of the screen
    // at what looks wrong, and the log says which pass made that pixel what it is.
    const bool moment = draw == 0 && s.moment_frame != 0 && s.frame == s.moment_frame;
    const bool traced = first != 0 && s.frame >= first && s.frame < first + frames && Config::Get().gpu_probe_x != ~0u;
    if ((!moment && !traced) || s.broken || s.probes.size() + kMaxTargets + 1 > kMostProbes) {
        return;
    }
    const u32 probe_x = Config::Get().gpu_probe_x != ~0u ? Config::Get().gpu_probe_x : kWidth / 2;
    const u32 probe_y = Config::Get().gpu_probe_x != ~0u ? Config::Get().gpu_probe_y : kHeight / 2;
    if (s.probe_buffer == VK_NULL_HANDLE) {
        void* data = nullptr;
        if (CreateHostBuffer(s, 16 * kMostProbes, VK_BUFFER_USAGE_TRANSFER_DST_BIT, &s.probe_buffer, &data, true)) {
            s.probe_data = static_cast<const u8*>(data);
        }
    }
    std::vector<Target*> pictures;
    for (Target* colour : s.pass_colours) {
        if (colour != nullptr && std::find(pictures.begin(), pictures.end(), colour) == pictures.end()) {
            pictures.push_back(colour);
        }
    }
    if (s.pass_depth != nullptr) {
        pictures.push_back(s.pass_depth);
    }
    if (draw != 0) { // after a draw: also the pictures that draw read as textures
        for (Target* read : s.pass_reads) {
            if (!read->depth && std::find(pictures.begin(), pictures.end(), read) == pictures.end()) {
                pictures.push_back(read);
            }
        }
    }
    for (Target* picture : pictures) {
        if (s.probe_buffer == VK_NULL_HANDLE || picture->image == VK_NULL_HANDLE) {
            break;
        }
        if (!s.recording) {
            BeginRecording(s);
        }
        EndScope(s);
        ClearFresh(Direct(s), *picture);
        MoveTo(Direct(s), *picture, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        const u32 x = static_cast<u32>(static_cast<u64>(probe_x) * picture->width / kWidth);
        const u32 y = static_cast<u32>(static_cast<u64>(probe_y) * picture->height / kHeight);
        VkBufferImageCopy region{};
        region.bufferOffset = 16 * s.probes.size();
        region.imageSubresource = VkImageSubresourceLayers{
            static_cast<VkImageAspectFlags>(picture->depth ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT), 0, 0, 1};
        region.imageOffset = VkOffset3D{static_cast<s32>(x < picture->width ? x : picture->width - 1),
                                        static_cast<s32>(y < picture->height ? y : picture->height - 1), 0};
        region.imageExtent = VkExtent3D{1, 1, 1};
        Vk::vkCmdCopyImageToBuffer(Direct(s), picture->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                                   s.probe_buffer, 1, &region);
        s.probes.push_back({s.pass_number, draw, picture->address, picture->format, x, y, picture->swap});
    }
}

void ProbeTable(State& s, u32 draw);

// gpu_probe_ps: after a draw with that pixel program, in the frames gpu_probe looks at: the first
// words of every buffer its user data names, as the game's memory has them now (logged here) and
// as the card's copy of the memory has them when the batch runs (copied to the probe buffer,
// logged when the frame is shown). They differ when the bytes reached the card late or wrong.
void ProbeMemory(State& s, u32 draw) {
    const u64 wanted = Config::Get().gpu_probe_ps;
    const u64 first = Chosen(s, Config::Get().gpu_trace);
    const u64 frames = std::max(1u, Config::Get().gpu_probe_frames);
    if (wanted == 0 || first == 0 || s.frame < first || s.frame >= first + frames || s.broken) {
        return;
    }
    const u64 pixel = (static_cast<u64>(s.sh[Pm4::kShPgmLoPs]) << 8) |
                      (static_cast<u64>(s.sh[Pm4::kShPgmLoPs + 1] & 0xFF) << 40);
    if (pixel != wanted || !s.recording) {
        return;
    }
    if (s.probe_buffer == VK_NULL_HANDLE) {
        void* data = nullptr;
        if (CreateHostBuffer(s, 16 * kMostProbes, VK_BUFFER_USAGE_TRANSFER_DST_BIT, &s.probe_buffer, &data, true)) {
            s.probe_data = static_cast<const u8*>(data);
        }
    }
    if (s.probe_buffer == VK_NULL_HANDLE) {
        return;
    }
    // The pixel program's user data, then the vertex program's: every four registers that hold a
    // buffer. 256 bytes of each (16 probe places), enough for a whole per-instance record.
    constexpr u32 kBytes = 256;
    for (u32 stage = 0; stage < 2; ++stage) {
        const u32* user_data = stage == 0 ? &s.sh[Pm4::kShPgmLoPs + 4] : &s.sh[0x04C];
        for (u32 reg = 0; reg + 4 <= 16; reg += 4) {
            const u32* w = user_data + reg;
            const u64 base = w[0] | (static_cast<u64>(w[1] & 0xFF) << 32);
            if ((base & 3) != 0 || base < s.memory_base || base + kBytes > s.memory_base + s.memory_size ||
                w[2] == 0 || (w[1] & 0xFF00) != 0 || s.probes.size() + kBytes / 16 > kMostProbes) {
                continue; // not a buffer
            }
            const u32* d = reinterpret_cast<const u32*>(base);
            std::string text;
            // The game's side: all the records, up to 1088 bytes (five instances of 212 bytes).
            const u64 all = static_cast<u64>((w[1] >> 16) & 0x3FFF) * w[2];
            const u32 words = static_cast<u32>(std::clamp<u64>(all, kBytes, 1088) / 4);
            for (u32 i = 0; i < words && base + 4ull * i + 4 <= s.memory_base + s.memory_size; ++i) {
                char part[12];
                std::snprintf(part, sizeof(part), " %08x", d[i]);
                text += part;
            }
            LOG_INFO(kLog, "probe memory, frame %llu pass %u draw %u: %s register %u names the buffer at %#llx "
                           "(stride %u, %u records); the game's memory has%s",
                     s.frame, s.pass_number, draw, stage == 0 ? "pixel" : "vertex", reg, base, (w[1] >> 16) & 0x3FFF,
                     w[2], text.c_str());
            if (!Config::Get().gpu_probe_card) {
                continue; // only the game's side: the copy below ends the pass's scope, which changes timing
            }
            EndScope(s);
            VkBufferCopy region{};
            region.srcOffset = base - s.memory_base;
            region.dstOffset = 16 * s.probes.size();
            region.size = kBytes;
            Vk::vkCmdCopyBuffer(Direct(s), s.memory, s.probe_buffer, 1, &region);
            for (u32 part = 0; part < kBytes / 16; ++part) {
                s.probes.push_back({s.pass_number, draw, base, VK_FORMAT_UNDEFINED, stage * 16 + reg, part, 0});
            }
        }
    }
    ProbeTable(s, draw);
}

// gpu_probe_table: with gpu_probe_ps, one record of a buffer the pixel program reaches through its
// table of extended user data (the table's address is in user data registers 12 and 13; the
// buffer's four words start at word gpu_probe_table of it). The record's number is taken from
// word gpu_probe_index of the first record of the vertex program's buffer in registers 4..7 (a
// per-instance record that carries it). Logged three times: the game's memory when the draw is
// recorded, the card's copy when the draw runs, and the game's memory again when the frame ends.
void ProbeTable(State& s, u32 draw) {
    const u32 table_word = Config::Get().gpu_probe_table;
    if (table_word == ~0u || s.probe_buffer == VK_NULL_HANDLE || s.probes.size() + 8 > kMostProbes) {
        return;
    }
    const auto inside = [&s](u64 address, u64 bytes) {
        return (address & 3) == 0 && address >= s.memory_base && address + bytes <= s.memory_base + s.memory_size;
    };
    const u32* pixel_data = &s.sh[Pm4::kShPgmLoPs + 4];
    const u64 table = pixel_data[12] | (static_cast<u64>(pixel_data[13]) << 32);
    const u32* instance_words = &s.sh[0x04C + 4];
    const u64 instances = instance_words[0] | (static_cast<u64>(instance_words[1] & 0xFF) << 32);
    if (!inside(table, 4ull * table_word + 16) || !inside(instances, 4ull * Config::Get().gpu_probe_index + 4)) {
        return;
    }
    const u32* w = reinterpret_cast<const u32*>(table) + table_word;
    const u64 base = w[0] | (static_cast<u64>(w[1] & 0xFF) << 32);
    const u32 stride = (w[1] >> 16) & 0x3FFF;
    const u32 index = reinterpret_cast<const u32*>(instances)[Config::Get().gpu_probe_index];
    const u64 record = base + static_cast<u64>(index) * stride;
    constexpr u32 kBytes = 128;
    if (!inside(record, kBytes)) {
        LOG_INFO(kLog, "probe table, frame %llu pass %u draw %u: buffer at %#llx, stride %u, %u records, record %u "
                       "is outside the memory", s.frame, s.pass_number, draw, base, stride, w[2], index);
        return;
    }
    const u32* d = reinterpret_cast<const u32*>(record);
    std::string text;
    for (u32 i = 0; i < kBytes / 4; ++i) {
        char part[12];
        std::snprintf(part, sizeof(part), " %08x", d[i]);
        text += part;
    }
    LOG_INFO(kLog, "probe table, frame %llu pass %u draw %u: buffer at %#llx, stride %u, %u records, record %u at "
                   "%#llx; when recorded the game's memory has%s",
             s.frame, s.pass_number, draw, base, stride, w[2], index, record, text.c_str());
    s.probe_later.push_back({record, s.pass_number, draw});
    if (!Config::Get().gpu_probe_card) {
        return;
    }
    EndScope(s);
    VkBufferCopy region{};
    region.srcOffset = record - s.memory_base;
    region.dstOffset = 16 * s.probes.size();
    region.size = kBytes;
    Vk::vkCmdCopyBuffer(Direct(s), s.memory, s.probe_buffer, 1, &region);
    for (u32 part = 0; part < kBytes / 16; ++part) {
        s.probes.push_back({s.pass_number, draw, record, VK_FORMAT_UNDEFINED, 32, part, 0});
    }
}

bool UsesFsr(const State& s) {
    return s.upscaler == Host::Upscaler::Kind::Fsr;
}

const char* UpscalerName(const State& s) {
    return UsesFsr(s) ? "FSR" : "DLSS";
}

bool UpscalerScene(const State& s, const Target& target) {
    return target.width < kWidth ||
           (UsesFsr(s) && target.width == kWidth && target.height == kHeight && Host::Upscaler::NativeFsr());
}

// DLSS (docs/dlss.md). The motion pass is over: a picture of two 16-bit floats at the scene's
// size, drawn with the scene's depth. That depth is kept as it is now in a picture of our own: the
// game clears it before its last pass, where DLSS runs.
void KeepUpscalerDepth(State& s, Target& motion, Target& depth) {
    if (s.upscaler_depth == nullptr || s.upscaler_depth->width != depth.width || s.upscaler_depth->height != depth.height ||
        s.upscaler_depth->format != depth.format) {
        auto copy = std::make_unique<Target>();
        copy->depth = true;
        copy->width = depth.width;
        copy->height = depth.height;
        copy->format = depth.format;
        if (!CreateTargetImage(s, copy.get())) {
            return;
        }
        VkImageViewCreateInfo view{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        view.image = copy->image;
        view.viewType = VK_IMAGE_VIEW_TYPE_2D;
        view.format = copy->format;
        view.subresourceRange = VkImageSubresourceRange{VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 1};
        if (!Check(s, Vk::vkCreateImageView(s.g->device, &view, nullptr, &s.upscaler_depth_view), "vkCreateImageView")) {
            return;
        }
        s.upscaler_depth = std::move(copy); // a picture it replaces stays behind (sizes change only at the start)
        LOG_INFO(kLog, "%s: the motion picture is at %#llx (%ux%u, Vulkan format %d); the scene's depth at %#llx "
                       "is kept from there on",
                 UpscalerName(s), motion.address, motion.width, motion.height, static_cast<int>(motion.format),
                 depth.address);
    }
    if (!s.recording) {
        BeginRecording(s);
    }
    EndScope(s);
    VkCommandBuffer commands = Direct(s);
    ClearFresh(commands, depth);
    MoveTo(commands, depth, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    MoveTo(commands, *s.upscaler_depth, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, false);
    s.upscaler_depth->fresh = false;
    VkImageCopy region{};
    region.srcSubresource = VkImageSubresourceLayers{VK_IMAGE_ASPECT_DEPTH_BIT, 0, 0, 1};
    region.dstSubresource = region.srcSubresource;
    region.extent = VkExtent3D{depth.width, depth.height, 1};
    Vk::vkCmdCopyImage(commands, depth.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, s.upscaler_depth->image,
                       VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
    s.upscaler_motion = &motion;
    s.upscaler_motion_frame = s.frame;
    s.upscaler_scene_depth = depth.address;
}

// The radical inverse of `index` in `base` (the Halton sequence): 0..1, evenly spread.
float Halton(u32 index, u32 base) {
    float value = 0.0f, part = 1.0f;
    while (index > 0) {
        part /= static_cast<float>(base);
        value += part * static_cast<float>(index % base);
        index /= base;
    }
    return value;
}

// DLSS's jitter (NVIDIA's guide; kam0n4ik's port): the draws of the scene are shifted by part of a
// pixel, another part each frame (Halton 2,3 minus a half, 8 x (output / render)^2 places, at least 8:
// 18 at Quality), so that DLSS sees the scene's detail between the pixels. Only draws into the
// scene's depth with the depth test on, before the motion pass of this frame (its vectors stay
// without the shift), and not full-screen passes: 6 vertices or fewer, one instance, and either
// no index buffer or a rectangle list. Until 26/11/2026 an index buffer did not count: a flat
// object of two triangles (a sheet of paper on a table, a poster) was taken for a full-screen pass
// and stayed in place while everything around it moved, so two sheets lying on each other, seen
// at a low angle, changed which one was in front with every place of the shift (the owner saw
// them fight). True when this draw is shifted; `jitter` gets the shift in render pixels.
bool UpscalerJitter(State& s, const Scope& scope, u64 index_address, u32 index_count, u32 depth_control, float jitter[2]) {
    const bool small = index_count <= 6 && s.instances <= 1 && s.indirect_args == 0;
    const bool full_screen = small && (index_address == 0 || s.uconfig[0x242] == 0x11 ||
                                       !Config::Get().dlss_jitter_small);
    if (s.upscaler_scene_depth == 0 || s.upscaler_off || scope.depth == nullptr ||
        scope.depth->address != s.upscaler_scene_depth || !UpscalerScene(s, *scope.depth) ||
        s.upscaler_motion_frame == s.frame || (depth_control & 2) == 0 || full_screen ||
        (scope.colours[0] != nullptr && scope.colours[0]->format == VK_FORMAT_R16G16_SFLOAT)) {
        return false;
    }
    if (small) { // each vertex program such a draw comes with, once: is it an object?
        static std::set<u64> seen;
        const u64 vertex = (static_cast<u64>(s.sh[0x048]) << 8) | (static_cast<u64>(s.sh[0x049] & 0xFF) << 40);
        if (seen.size() < 64 && seen.insert(vertex).second) {
            LOG_INFO(kLog, "%s: a draw of %u indices with an index buffer is shifted as an object: vs %#llx, ps %#llx, "
                           "primitive %#x, pass %u, %s, depth control %#x",
                     UpscalerName(s), index_count, vertex,
                     (static_cast<u64>(s.sh[Pm4::kShPgmLoPs]) << 8) | (static_cast<u64>(s.sh[Pm4::kShPgmLoPs + 1] & 0xFF) << 40),
                     s.uconfig[0x242], s.pass_number, scope.colours[0] != nullptr ? "with colour" : "depth only",
                     depth_control);
        }
    }
    if (s.upscaler_jitter_frame != s.frame) {
        const float ratio = static_cast<float>(kWidth) / static_cast<float>(scope.depth->width);
        const u32 places = std::max<u32>(8, static_cast<u32>(std::ceil(8.0f * ratio * ratio)));
        const u32 index = static_cast<u32>(s.frame % places) + 1;
        s.upscaler_jitter[0] = Halton(index, 2) - 0.5f;
        s.upscaler_jitter[1] = Halton(index, 3) - 0.5f;
        s.upscaler_jitter_frame = s.frame;
        // NVIDIA's guide: textures read log2(render / output) - 1 levels sharper (-1.58 at Quality).
        s.upscaler_texture_bias = static_cast<s32>(std::lround((std::log2(1.0f / ratio) - 1.0f) * 256.0f));
    }
    jitter[0] = s.upscaler_jitter[0];
    jitter[1] = s.upscaler_jitter[1];
    s.upscaler_jittered_draws = s.upscaler_jittered_frame == s.frame ? s.upscaler_jittered_draws + 1 : 1;
    s.upscaler_jittered_frame = s.frame;
    return true;
}

// A view with the same shape (`key`, as TargetSlot makes it) of another picture, as a texture slot.
u32 SlotWithKey(State& s, Target& target, u64 key) {
    key &= ~(1ull << 63); // not read while drawn into
    const auto found = target.texture_views.find(key);
    if (found != target.texture_views.end()) {
        return SlotAgain(s, target, found->second, key);
    }
    Flush(s, 3); // the descriptor set changes: nothing recorded with it may be waiting
    TextureView view;
    view.view = MakeTextureView(s, target, key);
    view.slot = view.view != VK_NULL_HANDLE ? s.textures.AddView(view.view, ReadLayout(target), false) : 0;
    view.asked = Log::Milliseconds();
    target.texture_views[key] = view;
    return view.slot;
}

// DLSS at the game's last pass: the scene (`colour`, after the game's anti-aliasing and the draws
// that follow it), the depth kept when the motion pass ended and the motion picture go in; a
// picture of our own the size of the game's finished picture (`picture`), s.upscaler_output, comes
// out. The game's last pass then reads that picture instead of the scene (as in kam0n4ik's port:
// whatever else the pass does stays). True when DLSS's picture is there for this frame (it runs
// once a frame: a second such draw reads the same picture).
// DLSS stops: the game's own last pass and FXAA from the next frame on. `retry`: a stop that may
// pass, tried again later by UpscalerTryAgain after 2, 5, 10, 20 and 30 seconds; a notice says so on
// the screen. Two kinds (Secundario's review of cd383e8): the bridge did not come up (`restart`
// false): a start of NGX costs a hitch and a lasting cause (an old driver, no nvngx_dlss.dll)
// fails every time, so three tries, in the first 17 seconds; a run of failed frames (`restart`
// true): each try stops NGX and starts it anew (Host::Dlss::Restart), not the same DLSS again.
constexpr u32 kUpscalerTries = 5;
constexpr u32 kUpscalerStartTries = 3;
constexpr u64 kUpscalerTryDelayMs[kUpscalerTries] = {2000, 5000, 10000, 20000, 30000};

void UpscalerStop(State& s, bool retry, const wchar_t* notice, bool restart = false) {
    if (!UsesFsr(s) && Host::Upscaler::FsrFallback() && s.upscaler_motion != nullptr &&
        Host::Upscaler::FitsFsrScene(s.upscaler_motion->width, s.upscaler_motion->height)) {
        s.upscaler = Host::Upscaler::Kind::Fsr;
        s.upscaler_tries = 0;
        s.upscaler_failures.Reset();
        s.upscaler_retry = false;
        s.upscaler_frame = 0;
        s.upscaler_frames = 0;
        s.upscaler_time = 0;
        return;
    }
    s.upscaler_off = true;
    Linker::RestoreGameFxaa();
    s.upscaler_restart = restart;
    s.upscaler_try_limit = restart ? kUpscalerTries : kUpscalerStartTries;
    s.upscaler_retry = retry && s.upscaler_tries < s.upscaler_try_limit;
    if (s.upscaler_retry) {
        s.upscaler_try_at = Log::Milliseconds() + kUpscalerTryDelayMs[s.upscaler_tries];
    }
    if (notice != nullptr) {
        Host::Notice::Show(notice, 4000);
    }
}

// A stopped DLSS tried again when its time has come: the bridge started again if it was not up;
// when DLSS can run, the FXAA is left out again and the next frame uses DLSS (its history starts
// again by itself: the frame before had none). Called at the game's last pass, before DLSS.
void UpscalerTryAgain(State& s) {
    if (!s.upscaler_off || !s.upscaler_retry) {
        return;
    }
    bool started = false;
    if (!s.upscaler_trying) {
        // A restart releases NGX's feature: the last frame DLSS ran in must be off the card, and
        // with at most a frame ahead of the card one four frames back is (besides the seconds).
        if (Log::Milliseconds() < s.upscaler_try_at || (s.upscaler_restart && s.frame < s.upscaler_frame + 4)) {
            return;
        }
        ++s.upscaler_tries;
        if (UsesFsr(s)) {
            Flush(s); // the GPU must be done with the context before the bridge destroys it
            started = Host::Upscaler::ResetFsr();
        } else {
            s.upscaler_trying = Host::Dlss::BeginTry(s.upscaler_restart); // NGX starts on its own thread
            if (s.upscaler_trying) {
                return;
            }
        }
    }
    if (s.upscaler_trying) {
        const int result = Host::Dlss::TryResult();
        if (result < 0) {
            return; // still starting
        }
        s.upscaler_trying = false;
        started = result == 1;
    }
    if (!started || !Host::Upscaler::Ready(s.upscaler)) {
        s.upscaler_retry = s.upscaler_tries < s.upscaler_try_limit;
        if (s.upscaler_retry) {
            s.upscaler_try_at = Log::Milliseconds() + kUpscalerTryDelayMs[s.upscaler_tries];
            LOG_INFO(kLog, "%s: try %u of %u failed; the next one in %llu s", UpscalerName(s), s.upscaler_tries, s.upscaler_try_limit,
                     kUpscalerTryDelayMs[s.upscaler_tries] / 1000);
        } else {
            LOG_WARN(kLog, "%s: %u tries failed; the game's own anti-aliasing for the rest of the run",
                     UpscalerName(s), s.upscaler_try_limit);
            Host::Notice::Show(UsesFsr(s) ? L"FSR could not start again:\nthe game's own anti-aliasing until the next start"
                                        : L"DLSS could not start again:\nthe game's own anti-aliasing until the next start", 5000);
        }
        return;
    }
    s.upscaler_off = false;
    s.upscaler_retry = false;
    s.upscaler_failures.Reset();
    Linker::ReapplyGameFxaa();
    LOG_INFO(kLog, "%s: it runs again (try %u of %u%s)", UpscalerName(s), s.upscaler_tries, s.upscaler_try_limit,
             s.upscaler_restart && !UsesFsr(s) ? ", NGX started anew" : "");
    Host::Notice::Show(UsesFsr(s) ? L"FSR is back" : L"DLSS is back", 3000);
}

// DLSS's picture (s.upscaler_output): the finished picture's size, the scene's format.
bool UpscalerOutput(State& s, const Target& colour, u32 width, u32 height) {
    if (s.upscaler_output == nullptr || s.upscaler_output->width != width || s.upscaler_output->height != height ||
        s.upscaler_output->format != colour.format) {
        VkFormatProperties properties{};
        Vk::vkGetPhysicalDeviceFormatProperties(s.g->physical, colour.format, &properties);
        if ((properties.optimalTilingFeatures & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT) == 0) {
            LOG_WARN(kLog, "%s cannot write a picture of Vulkan format %d (it takes no stores): the game's own last "
                           "pass from now on",
                     UpscalerName(s), static_cast<int>(colour.format));
            UpscalerStop(s, false, nullptr); // a format it never takes: not tried again
            return false;
        }
        auto output = std::make_unique<Target>();
        output->width = width;
        output->height = height;
        output->format = colour.format;
        output->swap = colour.swap;
        if (!CreateTargetImage(s, output.get())) {
            UpscalerStop(s, false, nullptr);
            return false;
        }
        s.upscaler_output = std::move(output); // a picture it replaces stays behind (sizes change only at the start)
    }
    return true;
}

// The camera passed to the motion pass at eboot 0x193d98 is stored at 0x807f2d2b8.
struct FsrCamera {
    float near_plane = 10.0f;
    float far_plane = 10'000'000.0f;
    float vertical_fov = 1.0f;
};

FsrCamera ReadFsrCamera() {
    constexpr u64 kRenderCamera = 0x807f2d2b8;
    constexpr u64 kProjection = 0x584;
    HANDLE process = GetCurrentProcess();
    u64 camera = 0;
    std::array<float, 6> projection{};
    // 0x581c90 builds the projection from near/far (+0x584/+0x588). The cropped vertical
    // FOV at +0x598 comes from 0x5810c0 and 0x581c00. Replays may lack the camera's pages.
    if (ReadProcessMemory(process, reinterpret_cast<const void*>(kRenderCamera), &camera, sizeof(camera), nullptr) &&
        camera >= AddrSpace::kImageBase &&
        camera <= AddrSpace::kArenaBase + AddrSpace::kArenaSize - kProjection - sizeof(projection) &&
        ReadProcessMemory(process, reinterpret_cast<const void*>(camera + kProjection),
                          projection.data(), sizeof(projection), nullptr) &&
        std::isfinite(projection[0]) && std::isfinite(projection[1]) && std::isfinite(projection[5]) &&
        projection[0] > 0.0f && projection[1] > projection[0] && projection[5] > 0.0f && projection[5] < 3.14f) {
        return {projection[0], projection[1], projection[5]};
    }
    static bool logged = false;
    if (!logged) {
        logged = true;
        LOG_WARN(kLog, "FSR: camera data unavailable; using the default near/far and vertical FOV");
    }
    return {};
}

// frame_generation (docs/dlss.md "Frame generation"), right after the upscaler ran in this frame:
// the kit takes the frame's depth and motion (the upscaler's own inputs, at the scene's size, with
// the same shift and scale), and the upscaler's picture is copied before the game draws its HUD
// over it: the kit tells the HUD from the scene by comparing that copy with the finished picture,
// and makes its in-between pictures from the scene only (FrameGenerationShow gives it the copy).
// `reset`: the upscaler's history started over in this frame.
void FrameGenerationPrepare(State& s, VkCommandBuffer commands, Target& depth, Target& motion, Target& output,
                            const SsnDlssFrame& frame, bool reset) {
    const VkImageLayout depth_layout = depth.layout, motion_layout = motion.layout;
    MoveTo(commands, depth, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL); // as the FSR upscaler reads them
    MoveTo(commands, motion, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    const auto image = [](const Target& target) {
        return SsnFsrImage{target.image, target.format, target.width, target.height, target.levels};
    };
    const FsrCamera camera = ReadFsrCamera();
    const u64 now = Log::Microseconds();
    SsnFsrFgPrepare prepare{};
    prepare.commands = commands;
    prepare.frame_id = s.frame;
    prepare.depth = image(depth);
    prepare.motion = image(motion);
    prepare.render_width = motion.width;
    prepare.render_height = motion.height;
    prepare.jitter_x = frame.jitter_x;
    prepare.jitter_y = frame.jitter_y;
    prepare.motion_scale_x = frame.motion_scale_x;
    prepare.motion_scale_y = frame.motion_scale_y;
    prepare.near_plane = camera.near_plane;
    prepare.far_plane = camera.far_plane;
    prepare.vertical_fov = camera.vertical_fov;
    prepare.view_space_to_meters = 0.01f; // as the FSR upscaler is told
    // The kit starts over where the upscaler does and after any frame it did not take.
    prepare.reset = reset || s.fg_prepared_frame + 1 != s.frame ? 1 : 0;
    prepare.frame_time_ms = prepare.reset ? 1000.0f / 60.0f : static_cast<float>(now - s.fg_time_us) / 1000.0f;
    // What DLSS Frame Generation also needs to read them (frame_generation=dlss; AMD's kit ignores it).
    prepare.depth_view = depth.layer_views.empty() ? VK_NULL_HANDLE : depth.layer_views[0];
    prepare.motion_view = motion.layer_views.empty() ? VK_NULL_HANDLE : motion.layer_views[0];
    prepare.depth_usage = TargetUsage(*s.g, depth);
    prepare.motion_usage = TargetUsage(*s.g, motion);
    prepare.motion_jittered = frame.motion_jittered;
    const auto* pose = Config::Get().fsr_fg_camera_info && s.upscaler_camera_frame == s.frame &&
                               s.upscaler_camera.pose && Host::Upscaler::FrameGenerationCameraInfoAvailable()
                           ? &*s.upscaler_camera.pose : nullptr;
    const bool prepared = Host::Upscaler::PrepareFrameGeneration(prepare, pose);
    MoveTo(commands, depth, depth_layout);
    MoveTo(commands, motion, motion_layout);
    // The kit binds its own programs: the caller sets the draws' state again (as after the upscaler).
    if (!prepared) {
        return; // this frame is shown alone (FrameGenerationShow)
    }
    if (pose && !s.fg_camera_info_logged) {
        s.fg_camera_info_logged = true;
        LOG_INFO("upscaler.camera", "frame %llu: FSR frame generation accepted world camera at (%.4f, %.4f, %.4f), "
                 "right (%.4f, %.4f, %.4f), up (%.4f, %.4f, %.4f), forward (%.4f, %.4f, %.4f)",
                 s.frame, pose->position[0], pose->position[1], pose->position[2],
                 pose->right[0], pose->right[1], pose->right[2], pose->up[0], pose->up[1], pose->up[2],
                 pose->forward[0], pose->forward[1], pose->forward[2]);
    }
    s.fg_prepared_frame = s.frame;
    s.fg_time_us = now;
    // The HUD-less copy, in one of two pictures in turns (the kit may still read the other).
    const u32 slot = static_cast<u32>(s.frame & 1);
    std::unique_ptr<Target>& copy = s.fg_hudless[slot];
    if (copy == nullptr || copy->width != output.width || copy->height != output.height ||
        copy->format != output.format) {
        auto made = std::make_unique<Target>();
        made->width = output.width;
        made->height = output.height;
        made->format = output.format;
        made->swap = output.swap;
        if (!CreateTargetImage(s, made.get())) {
            return;
        }
        copy = std::move(made); // a picture it replaces stays behind (sizes change only at the start)
    }
    MoveTo(commands, output, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    MoveTo(commands, *copy, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, false);
    copy->fresh = false;
    VkImageCopy region{};
    region.srcSubresource = VkImageSubresourceLayers{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    region.dstSubresource = region.srcSubresource;
    region.extent = VkExtent3D{output.width, output.height, 1};
    Vk::vkCmdCopyImage(commands, output.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, copy->image,
                       VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
    s.fg_hudless_frame = s.frame;
    if (s.fg_hudless_frame % 600 == 0 || s.upscaler_frames == 0) {
        LOG_INFO(kLog, "frame %llu: frame generation takes the depth and motion at %ux%u%s", s.frame, motion.width,
                 motion.height, prepare.reset ? " (it starts over)" : "");
    }
}

void SampleUpscalerCamera(State& s, bool cuts) {
    if (s.upscaler_camera_frame == s.frame || !Host::Upscaler::CameraImageSupported() || Replay::Playing()) {
        return;
    }
    auto camera = Host::Upscaler::ReadCameraSample(cuts);
    if (cuts && s.upscaler_camera_frame + 1 == s.frame && s.upscaler_camera_frame != 0) {
        if (const char* reason = Host::Upscaler::CameraCutReason(s.upscaler_camera, camera)) {
            s.upscaler_camera_cut = s.frame;
            const auto shot = camera.shot.value_or(Host::Upscaler::CameraShot{});
            LOG_INFO("upscaler.camera", "frame %llu: camera cut (%s), camera %#llx, history %d, "
                     "sequence %#llx chunk %d shot %d", s.frame, reason, camera.camera, camera.history.value_or(0),
                     shot.sequence, shot.chunk, shot.shot);
        }
    }
    s.upscaler_camera = camera;
    s.upscaler_camera_frame = s.frame;
}

bool RunUpscaler(State& s, Target& colour, u32 out_width, u32 out_height) {
    if (s.upscaler_frame == s.frame && s.upscaler_output != nullptr) {
        return true;
    }
    if (s.upscaler_failed_frame == s.frame) {
        return false; // it already failed in this frame: not evaluated a second time
    }
    if (s.upscaler_off || s.upscaler_motion == nullptr || s.upscaler_motion_frame != s.frame || s.upscaler_depth == nullptr ||
        colour.layer_views.empty() || s.upscaler_motion->layer_views.empty() ||
        !UpscalerOutput(s, colour, out_width, out_height)) {
        return false;
    }
    Target& motion = *s.upscaler_motion;
    Target& depth = *s.upscaler_depth;
    Target& output = *s.upscaler_output;
    const bool fsr = UsesFsr(s);
    bool prepared = true;
    bool new_context = false;
    if (fsr) {
        if (colour.layers != 1 || motion.layers != 1 || depth.layers != 1 ||
            motion.width != colour.width || motion.height != colour.height ||
            depth.width != colour.width || depth.height != colour.height) {
            return false;
        }
        const SsnFsrContext context{colour.width, colour.height, out_width, out_height,
                                    static_cast<int>(Host::Upscaler::FsrMode()), 1, 0};
        new_context = !Host::Upscaler::FsrPrepared(context);
        if (new_context) {
            Flush(s);
            prepared = Host::Upscaler::PrepareFsr(context);
        }
    }
    if (!s.recording) {
        BeginRecording(s);
    }
    ComputeBarrier(s); // the scene or the motion may have been written by a compute program last
    EndScope(s);
    VkCommandBuffer commands = Direct(s);
    MoveTo(commands, colour, fsr ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL : ReadLayout(colour));
    MoveTo(commands, motion, fsr ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL : ReadLayout(motion));
    MoveTo(commands, depth, fsr ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL
                               : VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL);
    MoveTo(commands, output, VK_IMAGE_LAYOUT_GENERAL, false);
    output.fresh = false;
    const auto image = [](const Target& target, VkImageView view, VkImageAspectFlags aspect) {
        return SsnDlssImage{target.image, view, target.format, target.width, target.height, aspect};
    };
    SsnDlssFrame frame{};
    frame.commands = commands;
    frame.colour = image(colour, colour.layer_views[0], VK_IMAGE_ASPECT_COLOR_BIT);
    frame.depth = image(depth, s.upscaler_depth_view, VK_IMAGE_ASPECT_DEPTH_BIT);
    frame.motion = image(motion, motion.layer_views[0], VK_IMAGE_ASPECT_COLOR_BIT);
    frame.output = image(output, output.layer_views[0], VK_IMAGE_ASPECT_COLOR_BIT);
    frame.render_width = colour.width;
    frame.render_height = colour.height;
    // The game's motion values are this frame's place minus the previous frame's, as a part of the
    // picture (kam0n4ik's port, measured there); DLSS wants render pixels pointing back to the
    // previous frame.
    const float sign = Config::Get().dlss_motion_flip ? 1.0f : -1.0f;
    frame.motion_scale_x = sign * static_cast<float>(motion.width);
    frame.motion_scale_y = sign * static_cast<float>(motion.height);
    frame.depth_inverted = 1; // the game's depth is reversed (D32F, the sky is 0)
    if (s.upscaler_jittered_frame == s.frame) { // the same shift as the scene's draws, sign (+, +) as kam0n4ik measured
        frame.jitter_x = s.upscaler_jitter[0];
        frame.jitter_y = s.upscaler_jitter[1];
    }
    // History starts again after a frame without DLSS, or a pause of over a quarter of a second (a
    // menu, a load: kam0n4ik's port does the same).
    // While a replay is recorded the game runs at a few frames a second (the recorder's work): the
    // pause rule would start the history again every frame there, and the replay would not.
    const u64 now = GetTickCount64();
    const bool paused = now - s.upscaler_time > 250 && !Replay::Recording() && !Replay::Playing(); // review N9
    const auto& config = Config::Get();
    const bool frame_generation = config.frame_generation != 0 && Host::Presenter::FrameGenerationOn();
    if (config.upscaler_camera_cuts ||
        (config.fsr_fg_camera_info && frame_generation && Host::Upscaler::FrameGenerationCameraInfoAvailable())) {
        SampleUpscalerCamera(s, config.upscaler_camera_cuts);
    }
    frame.reset = s.upscaler_frame + 1 != s.frame || paused || s.upscaler_camera_cut != 0 ? 1 : 0;
    const u64 fsr_now = fsr ? Log::Microseconds() : 0;
    bool ran = false;
    if (fsr && prepared) {
        const auto fsr_image = [](const Target& image) {
            return SsnFsrImage{image.image, image.format, image.width, image.height, image.levels};
        };
        const FsrCamera camera = ReadFsrCamera();
        if (s.upscaler_frames == 0) {
            LOG_INFO(kLog, "FSR: camera near %.4g, far %.4g, vertical FOV %.4g radians",
                     camera.near_plane, camera.far_plane, camera.vertical_fov);
        }
        SsnFsrFrame fsr_frame{};
        fsr_frame.commands = commands;
        fsr_frame.colour = fsr_image(colour);
        fsr_frame.depth = fsr_image(depth);
        fsr_frame.motion = fsr_image(motion);
        fsr_frame.output = fsr_image(output);
        fsr_frame.jitter_x = frame.jitter_x;
        fsr_frame.jitter_y = frame.jitter_y;
        fsr_frame.motion_scale_x = frame.motion_scale_x;
        fsr_frame.motion_scale_y = frame.motion_scale_y;
        fsr_frame.near_plane = camera.near_plane;
        fsr_frame.far_plane = camera.far_plane;
        fsr_frame.vertical_fov = camera.vertical_fov;
        fsr_frame.view_space_to_meters = 0.01f;
        fsr_frame.reset = frame.reset || new_context || s.upscaler_frames == 0;
        fsr_frame.frame_time_ms = fsr_frame.reset ? 1000.0f / 60.0f
                                                  : static_cast<float>(fsr_now - s.fsr_time_us) / 1000.0f;
        ran = Host::Upscaler::EvaluateFsr(fsr_frame);
    } else if (!fsr) {
        ran = Host::Dlss::Evaluate(&frame);
    }
    if (frame_generation && ran) {
        FrameGenerationPrepare(s, commands, depth, motion, output, frame, frame.reset != 0 || new_context);
    }
    if (ran && s.upscaler_camera_cut != 0) {
        LOG_INFO("upscaler.camera", "frame %llu: %s history reset for camera cut at frame %llu; frame "
                 "generation prepare %s", s.frame, fsr ? "FSR" : "DLSS", s.upscaler_camera_cut,
                 s.fg_prepared_frame == s.frame ? "reset" : "unavailable");
        s.upscaler_camera_cut = 0;
    }
    // What DLSS wrote is seen by what comes next, and the draws' state is set again: NGX's own
    // commands change the command buffer's state (NVIDIA's guide).
    VkMemoryBarrier barrier{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    barrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
    barrier.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
    Vk::vkCmdPipelineBarrier(commands, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1,
                             &barrier, 0, nullptr, 0, nullptr);
    const VkDescriptorSet sets[2] = {s.memory_set, s.texture_set};
    Vk::vkCmdBindDescriptorSets(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, s.layout, 0, 2, sets, 0, nullptr);
    s.state_is_set = s.view_is_set = false;
    s.set_pipeline = VK_NULL_HANDLE;
    if (fsr) {
        MoveTo(commands, colour, ReadLayout(colour));
        MoveTo(commands, motion, ReadLayout(motion));
        MoveTo(commands, depth, ReadLayout(depth));
    }
    if (!ran) { // this frame gets the game's own last pass; DLSS is tried again in the next one
        s.upscaler_failed_frame = s.frame;
        if (!prepared || s.upscaler_failures.Record(s.frame, Log::Microseconds())) {
            if (prepared) {
                LOG_WARN(kLog, "%s failed on at least %u consecutive frames over at least %.3f s: "
                               "the game's own last pass for this frame",
                         UpscalerName(s), Timing::kDlssMinFailures, Timing::kDlssFailureUs / 1'000'000.0);
            } else {
                LOG_WARN(kLog, "FSR could not prepare the context");
            }
            UpscalerStop(s, true, fsr ? L"FSR stopped working:\nthe game's own anti-aliasing for now"
                                       : L"DLSS stopped working:\nthe game's own anti-aliasing for now", true);
        }
        return false;
    }
    s.upscaler_failures.Reset();
    MoveTo(commands, output, ReadLayout(output));
    if (s.upscaler_frames > 0 && s.upscaler_frame + 1 != s.frame && s.upscaler_returns++ < 100) {
        LOG_INFO(kLog, "frame %llu: %s runs again after %llu frames without it (the scene at %ux%u)", s.frame,
                 UpscalerName(s), s.frame - s.upscaler_frame - 1, colour.width, colour.height);
    }
    if (s.upscaler_frames % 600 == 100) { // now and then: is the scene shifted (DLSS needs it)?
        LOG_INFO(kLog, "frame %llu: %s frame %llu; the scene shifted by (%.3f, %.3f) render pixels in %u draws",
                 s.frame, UpscalerName(s), s.upscaler_frames, frame.jitter_x, frame.jitter_y,
                 s.upscaler_jittered_frame == s.frame ? s.upscaler_jittered_draws : 0);
    }
    if (s.upscaler_frames++ == 0) {
        if (fsr && Host::Upscaler::FsrFallback()) {
            // Start the notice's timer when a reconstructed picture can reach the window.
            Host::Upscaler::AnnounceFsrFallback();
        }
        LOG_INFO(kLog, "frame %llu: %s completes the scene at %#llx (%ux%u) to %ux%u; %s",
                 s.frame, UpscalerName(s), colour.address, colour.width, colour.height, output.width, output.height,
                 fsr && colour.width == output.width ? "the game draws over the result at native size"
                                                    : "the game's last pass reads it");
    }
    s.upscaler_frame = s.frame;
    s.upscaler_time = now;
    s.fsr_time_us = fsr_now;
    return true;
}

// Late world icons test scene depth before the game clears it for the HUD. Keep the full-size
// attachment's contents between overlay draws, and refresh them when the guest depth changes.
Target* OverlayDepth(State& s, Target& source, u32 layer) {
    if (s.upscaler_overlay_depth == nullptr || s.upscaler_overlay_depth->format != source.format) {
        auto depth = std::make_unique<Target>();
        depth->depth = true;
        depth->width = kWidth;
        depth->height = kHeight;
        depth->format = source.format;
        if (!CreateTargetImage(s, depth.get())) {
            return nullptr;
        }
        s.upscaler_overlay_depth = std::move(depth);
        s.upscaler_overlay_depth_frame = ~0ull;
        VkFormatProperties properties{};
        Vk::vkGetPhysicalDeviceFormatProperties(s.g->physical, source.format, &properties);
        constexpr VkFormatFeatureFlags kBlitFeatures = VK_FORMAT_FEATURE_BLIT_SRC_BIT | VK_FORMAT_FEATURE_BLIT_DST_BIT;
        s.upscaler_overlay_depth_can_blit = (properties.optimalTilingFeatures & kBlitFeatures) == kBlitFeatures;
        if (!s.upscaler_overlay_depth_can_blit) {
            LOG_WARN(kLog, "overlay depth: format %d cannot be blitted; using a cleared attachment",
                     static_cast<int>(source.format));
        }
    }
    Target& depth = *s.upscaler_overlay_depth;
    // overlay_scene_depth=0 (tests): a cleared attachment, as before 03/12/2026.
    const bool can_blit = s.upscaler_overlay_depth_can_blit && Config::Get().overlay_scene_depth;
    const bool same_source = s.upscaler_overlay_depth_source == source.image &&
                             s.upscaler_overlay_depth_layer == layer &&
                             s.upscaler_overlay_depth_write == source.written;
    if (s.upscaler_overlay_depth_frame == s.frame && (same_source || !can_blit)) {
        return &depth;
    }
    s.upscaler_overlay_depth_frame = s.frame;
    s.upscaler_overlay_depth_source = source.image;
    s.upscaler_overlay_depth_layer = layer;
    s.upscaler_overlay_depth_write = source.written;
    if (!s.recording) {
        BeginRecording(s);
    }
    EndScope(s);
    const VkCommandBuffer commands = Direct(s);
    if (!can_blit) {
        depth.fresh = true;
        ClearFresh(commands, depth);
        return &depth;
    }

    ClearFresh(commands, source);
    MoveTo(commands, source, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    if (depth.layout == VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL) {
        ImageBarrier(commands, depth.image, AspectOf(depth), depth.layout, depth.layout);
    } else {
        MoveTo(commands, depth, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    }
    depth.fresh = false;
    VkImageBlit regions[2]{};
    const VkImageAspectFlags aspects[] = {VK_IMAGE_ASPECT_DEPTH_BIT, VK_IMAGE_ASPECT_STENCIL_BIT};
    for (u32 i = 0; i < 2; ++i) {
        regions[i].srcSubresource = VkImageSubresourceLayers{aspects[i], 0, layer, 1};
        regions[i].dstSubresource = VkImageSubresourceLayers{aspects[i], 0, 0, 1};
        regions[i].srcOffsets[1] = {static_cast<s32>(source.width), static_cast<s32>(source.height), 1};
        regions[i].dstOffsets[1] = {static_cast<s32>(depth.width), static_cast<s32>(depth.height), 1};
    }
    Vk::vkCmdBlitImage(commands, source.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, depth.image,
                       VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 2, regions, VK_FILTER_NEAREST);
    if (s.frame == Chosen(s, Config::Get().gpu_trace)) {
        LOG_INFO(kLog, "overlay depth: frame %llu pass %u source %#llx layer %u write %llu (%ux%u to %ux%u)",
                 s.frame, s.pass_number, source.address, layer, source.written, source.width, source.height, depth.width,
                 depth.height);
    }
    return &depth;
}

// Replace all three pictures together. Only pictures that have never been submitted can be freed here.
bool AllocateSteadyPictures(State& s, State::SteadyChain& c, const Target& lit) {
    decltype(c.mean) pending;
    for (auto& picture : pending) {
        auto made = std::make_unique<Target>();
        made->width = lit.width;
        made->height = lit.height;
        made->format = lit.format;
        made->swap = lit.swap;
        if (!CreateTargetImage(s, made.get(), false)) {
            for (const auto& unused : pending) {
                if (unused != nullptr) {
                    DestroyUnusedImage(s.g->device, unused->image, unused->image_memory, unused->layer_views);
                    s.target_bytes -= unused->image_bytes;
                }
            }
            s.steady_pictures_off = true;
            return false;
        }
        picture = std::move(made);
    }
    c.mean = std::move(pending); // old images may still be in flight
    return true;
}

// dlss_steady_bloom: brings the running mean of the lit scene up to date, once a frame, and gives
// the picture the bloom reads (nullptr: it cannot be made). The mean of the frame before is looked
// up where each pixel was then, by the motion picture DLSS gets; after a frame without it (a cut,
// a menu) the mean starts again from the lit scene as it is.
Target* SteadyMean(State& s, Target& lit, u32 which = 0) {
    if (s.steady_pictures_off) {
        return nullptr;
    }
    State::SteadyChain& c = s.steady_chain[which];
    if (c.frame == s.frame && c.mean[2] != nullptr) {
        // Once a frame, and only for the picture it was made from: a second draw that reads another
        // picture of the same shape keeps what it reads (fifth review, R1).
        return lit.address == c.source ? c.mean[2].get() : nullptr;
    }
    if (s.upscaler_motion == nullptr) {
        return nullptr;
    }
    Target& motion = *s.upscaler_motion;
    if (lit.layer_views.empty() || motion.layer_views.empty() || !s.steady.Ready(s.g->device)) {
        return nullptr;
    }
    const bool fresh = c.mean[0] == nullptr || c.mean[0]->width != lit.width || c.mean[0]->height != lit.height;
    if (fresh && !AllocateSteadyPictures(s, c, lit)) {
        return nullptr;
    }
    const bool follows = !fresh && c.frame + 1 == s.frame;
    Target& before = *c.mean[c.index];
    Target& to = *c.mean[c.index ^ 1];
    if (!s.recording) {
        BeginRecording(s);
    }
    ComputeBarrier(s);
    EndScope(s);
    VkCommandBuffer commands = Direct(s);
    ClearFresh(commands, before);
    MoveTo(commands, lit, ReadLayout(lit));
    MoveTo(commands, before, ReadLayout(before));
    MoveTo(commands, motion, ReadLayout(motion));
    Target& root = *c.mean[2];
    MoveTo(commands, to, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, false);
    MoveTo(commands, root, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, false);
    to.fresh = root.fresh = false;
    const u32 slot = which * 4 + static_cast<u32>(s.frame & 3); // the commands of four frames ago have run
    const VkImageView views[3] = {lit.layer_views[0], before.layer_views[0], motion.layer_views[0]};
    const VkImageLayout layouts[3] = {ReadLayout(lit), ReadLayout(before), ReadLayout(motion)};
    s.steady.SetSources(slot, views, layouts);
    // The game's motion values are this frame's place minus the previous frame's, as a part of the
    // picture (RunUpscaler).
    const float sign = Config::Get().dlss_motion_flip ? -1.0f : 1.0f;
    const float weight = follows ? 1.0f / static_cast<float>(std::max<u32>(1, Config::Get().dlss_steady_bloom)) : 1.0f;
    s.steady.Draw(commands, slot, to.layer_views[0], root.layer_views[0], VkExtent2D{to.width, to.height}, weight,
                  sign, sign);
    MoveTo(commands, to, ReadLayout(to));
    MoveTo(commands, root, ReadLayout(root));
    // The pass bound its own pipeline and set: the draws' state is set again (as after DLSS).
    const VkDescriptorSet sets[2] = {s.memory_set, s.texture_set};
    Vk::vkCmdBindDescriptorSets(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, s.layout, 0, 2, sets, 0, nullptr);
    s.state_is_set = s.view_is_set = false;
    s.set_pipeline = VK_NULL_HANDLE;
    if (c.frame == ~0ull) {
        LOG_INFO(kLog, "frame %llu: the %s (pixel program %#llx) reads a running mean of the lit scene at %#llx "
                       "(%ux%u) over about %u frames (%s)", s.frame,
                 which == 0 ? "bloom" : "depth of field's half-size copy",
                 (static_cast<u64>(s.sh[Pm4::kShPgmLoPs]) << 8) |
                              (static_cast<u64>(s.sh[Pm4::kShPgmLoPs + 1] & 0xFF) << 40),
                 lit.address, lit.width, lit.height, Config::Get().dlss_steady_bloom,
                 which == 0 ? "dlss_steady_bloom" : "dlss_steady_focus");
    }
    c.index ^= 1;
    c.frame = s.frame;
    c.source = lit.address;
    return &root;
}

// DLSS (docs/dlss.md): whether a draw into the scene picture goes, at the finished picture's size,
// into DLSS's picture instead. In a frame with the 3D scene: the draws after the anti-aliasing pass
// (the first single triangle over the scene after the motion pass); DLSS runs before the first of
// them. In a frame without it (a cut-scene played as a film, a menu: no motion pass and no depth
// written before the first draw into the scene picture): all of them, the film and its subtitles
// too. The game's last pass then reads DLSS's picture (DrawOne), so these keep the full size that
// the smaller scene took from them.
bool UpscalerOverlay(State& s, u32 index_count, u64 index_address) {
    Target& scene = *s.upscaler_scene;
    if (s.upscaler_flat_frame != s.frame) { // the first draw into the scene picture in this frame
        s.upscaler_flat_frame = s.frame;
        // A film is playing (a picture was decoded just now), with no motion pass in this frame or
        // the one before, and no depth written yet. Only films: a menu over a frozen scene draws
        // pictures the menu reads itself (the pause menu's map: owner, 21/11/2026), which must stay.
        s.upscaler_flat = Libs::Videodec::PlayingRecently() && s.upscaler_motion_frame + 1 < s.frame &&
                      s.upscaler_depth_written_frame != s.frame;
    }
    if (s.upscaler_flat && s.upscaler_motion_frame == s.frame) { // a 3D frame after all (the first after a film)
        s.upscaler_flat = false;
        s.upscaler_overlay_frame = ~0ull; // decided again, with DLSS, at the first draw over the scene
    }
    if (!s.upscaler_flat) {
        if (s.upscaler_motion_frame != s.frame) {
            return false; // the scene is being made
        }
        if (s.upscaler_resolve_frame != s.frame) {
            if (index_count == 3 && index_address == 0 && s.indirect_args == 0) {
                s.upscaler_resolve_frame = s.frame; // the anti-aliasing: into the scene, as the game draws it
            }
            return false;
        }
    }
    if (s.upscaler_overlay_frame != s.frame) { // the first draw over the scene: decided for the whole frame
        s.upscaler_overlay_frame = s.frame;
        s.upscaler_overlay_on = s.upscaler_flat ? UpscalerOutput(s, scene, kWidth, kHeight) : RunUpscaler(s, scene, kWidth, kHeight);
        if (s.upscaler_overlay_on && s.upscaler_frames > 0 && s.upscaler_flat) {
            static u32 noted = 0;
            if (noted++ < 20) {
                LOG_INFO(kLog, "frame %llu: no 3D scene (a film or a menu): its draws into the scene picture go into "
                               "a picture of %ux%u", s.frame, kWidth, kHeight);
            }
        }
    }
    return s.upscaler_overlay_on;
}

// A pass is over. Keeps a copy of one of its pictures when a setting asks to see it as it is now
// (later passes of the frame may draw over it), and writes the trace line.
void EndPass(State& s) {
    if (s.pass_number == 0) {
        return;
    }
    if (Host::Upscaler::Ready(s.upscaler) && !s.upscaler_off && !s.broken && s.pass_colours[0] != nullptr &&
        s.pass_colours[0]->format == VK_FORMAT_R16G16_SFLOAT && UpscalerScene(s, *s.pass_colours[0]) &&
        s.pass_depth != nullptr && s.pass_depth->width == s.pass_colours[0]->width && s.pass_depth->height == s.pass_colours[0]->height) {
        KeepUpscalerDepth(s, *s.pass_colours[0], *s.pass_depth);
    }
    Target* wanted = nullptr;
    if (Config::Get().gpu_show_pass == s.pass_number) {
        for (u32 n = kMaxTargets; n-- > 0;) {
            wanted = s.pass_colours[n] != nullptr ? s.pass_colours[n] : wanted;
        }
    } else if (Config::Get().gpu_target < kMaxTargets && s.pass_is_scene) {
        wanted = s.pass_colours[Config::Get().gpu_target];
    }
    if (wanted == nullptr && Config::Get().gpu_show_pass == s.pass_number && s.pass_depth != nullptr &&
        s.frame == Chosen(s, Config::Get().gpu_save) && !s.broken) {
        Target& depth = *s.pass_depth;
        const u64 size = 4ull * depth.width * depth.height;
        if (s.depth_copy == VK_NULL_HANDLE || s.depth_copy_size < size) {
            void* data = nullptr;
            if (CreateHostBuffer(s, size, VK_BUFFER_USAGE_TRANSFER_DST_BIT, &s.depth_copy, &data, true)) {
                s.depth_copy_data = static_cast<const float*>(data);
                s.depth_copy_size = size;
            }
        }
        if (s.depth_copy != VK_NULL_HANDLE && s.depth_copy_size >= size) {
            if (!s.recording) {
                BeginRecording(s);
            }
            EndScope(s);
            ClearFresh(Direct(s), depth);
            MoveTo(Direct(s), depth, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
            VkBufferImageCopy region{};
            region.imageSubresource = VkImageSubresourceLayers{VK_IMAGE_ASPECT_DEPTH_BIT, 0, 0, 1};
            region.imageExtent = VkExtent3D{depth.width, depth.height, 1};
            Vk::vkCmdCopyImageToBuffer(Direct(s), depth.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, s.depth_copy,
                                       1, &region);
            s.depth_copy_width = depth.width;
            s.depth_copy_height = depth.height;
            s.depth_copy_pass = s.pass_number;
        }
    }
    if (wanted != nullptr && !s.broken) {
        if (s.snapshot == nullptr || s.snapshot->format != wanted->format ||
            s.snapshot->width != wanted->width || s.snapshot->height != wanted->height) {
            Flush(s);
            s.snapshot = std::make_unique<Target>();
            s.snapshot->width = wanted->width;
            s.snapshot->height = wanted->height;
            s.snapshot->format = wanted->format;
            if (!CreateTargetImage(s, s.snapshot.get())) {
                return;
            }
        }
        if (!s.recording) {
            BeginRecording(s);
        }
        VkImageCopy region{};
        region.srcSubresource = VkImageSubresourceLayers{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        region.dstSubresource = region.srcSubresource;
        region.extent = VkExtent3D{wanted->width, wanted->height, 1};
        EndScope(s);
        ClearFresh(Direct(s), *wanted);
        s.snapshot->fresh = false;
        MoveTo(Direct(s), *wanted, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        MoveTo(Direct(s), *s.snapshot, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, false);
        Vk::vkCmdCopyImage(Direct(s), wanted->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                           s.snapshot->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
        s.snapshot_frame = s.frame;
    }
    ProbePass(s, 0);
    if (s.frame == Chosen(s, Config::Get().gpu_trace)) {
        LOG_INFO(kLog, "trace %3u: %s: %u drawn, %u clears, %u draw nothing, %u wait, %u no vertex "
                       "program, %u no pixel program, %u other; last vertex program %#llx, last pixel program %#llx",
                 s.pass_number, s.trace_pass.c_str(), s.trace_counts[0], s.trace_counts[1],
                 s.trace_counts[2], s.trace_counts[3], s.trace_counts[4], s.trace_counts[5],
                 s.trace_counts[6],
                 s.trace_vertex, s.trace_pixel);
    }
    std::memset(s.trace_counts, 0, sizeof(s.trace_counts));
}

// gpu_trace_pass: one draw of the pass being listed, with the registers that decide what it does
// and, from the interpreter, where its vertices end up (instance 0 only).
void TraceDraw(State& s, u64 index_address, u32 index_count, u32 number) {
    const u64 vertex = (static_cast<u64>(s.sh[0x048]) << 8) | (static_cast<u64>(s.sh[0x049] & 0xFF) << 40);
    const u64 pixel = (static_cast<u64>(s.sh[Pm4::kShPgmLoPs]) << 8) |
                      (static_cast<u64>(s.sh[Pm4::kShPgmLoPs + 1] & 0xFF) << 40);
    LOG_INFO(kLog, "trace draw %u: %u indices at %#llx, %u instances, primitive %#x, vs %#llx, ps %#llx, "
                   "render control %#x, override %#x %#x, depth control %#x, shader control %#x, colour control "
                   "%#x, masks %#x, clip %#x, polygon %#x, stencil %#x %#x %#x, blend of target 0 %#x",
             number, index_count, index_address, s.instances, s.uconfig[0x242], vertex, pixel, s.ctx[0x000],
             s.ctx[0x003], s.ctx[0x004], s.ctx[0x200], s.ctx[0x203], s.ctx[0x202], s.ctx[0x08E], s.ctx[0x204],
             s.ctx[0x205], s.ctx[0x10B], s.ctx[0x10C], s.ctx[0x10D], s.ctx[0x1E0]);
    LOG_INFO(kLog, "    vertex output control %#x, user clip plane 0: %g %g %g %g, plane 1: %g %g %g %g",
             s.ctx[0x207], F(s.ctx[0x16F]), F(s.ctx[0x170]), F(s.ctx[0x171]), F(s.ctx[0x172]), F(s.ctx[0x173]),
             F(s.ctx[0x174]), F(s.ctx[0x175]), F(s.ctx[0x176]));
    LOG_INFO(kLog, "    viewport x %g %g, y %g %g, z %g %g, z range %g..%g, depth offset %g %g %g, scissor %#x %#x, "
                   "depth info %#x, stencil info %#x",
             F(s.ctx[0x10F]), F(s.ctx[0x110]), F(s.ctx[0x111]), F(s.ctx[0x112]), F(s.ctx[0x113]), F(s.ctx[0x114]),
             F(s.ctx[0x0B4]), F(s.ctx[0x0B5]), F(s.ctx[0x2DF]), F(s.ctx[0x2E0]), F(s.ctx[0x2E1]), s.ctx[0x090],
             s.ctx[0x091], s.ctx[0x010], s.ctx[0x011]);
    LOG_INFO(kLog, "    colour target 0 at %#llx: info %#x, view %#x, export formats %#x, shader mask %#x",
             static_cast<u64>(s.ctx[0x318]) << 8, s.ctx[0x31C], s.ctx[0x31B], s.ctx[0x1C5], s.ctx[0x08F]);
    LOG_INFO(kLog, "    scissors: screen %#x %#x, window offset %#x, window %#x %#x, clip rule %#x, clip rect 0 %#x %#x, "
                   "generic %#x %#x, viewport 0 %#x %#x, mode control %#x",
             s.ctx[0x00C], s.ctx[0x00D], s.ctx[0x080], s.ctx[0x081], s.ctx[0x082], s.ctx[0x083], s.ctx[0x084],
             s.ctx[0x085], s.ctx[0x090], s.ctx[0x091], s.ctx[0x094], s.ctx[0x095], s.ctx[0x292]);
    // What feeds the pixel program's attributes (SPI_PS_INPUT_CNTL_n: bits 0..4 the vertex parameter,
    // bit 5 a constant instead, bit 10 flat) and which weights it starts with.
    LOG_INFO(kLog, "    pixel inputs: vertex outputs %#x, weights enabled %#x, address %#x, in control %#x, "
                   "barycentric control %#x; attributes 0..15: %x %x %x %x %x %x %x %x %x %x %x %x %x %x %x %x",
             s.ctx[0x1B1], s.ctx[0x1B3], s.ctx[0x1B4], s.ctx[0x1B6], s.ctx[0x1B8], s.ctx[0x191], s.ctx[0x192],
             s.ctx[0x193], s.ctx[0x194], s.ctx[0x195], s.ctx[0x196], s.ctx[0x197], s.ctx[0x198], s.ctx[0x199],
             s.ctx[0x19A], s.ctx[0x19B], s.ctx[0x19C], s.ctx[0x19D], s.ctx[0x19E], s.ctx[0x19F], s.ctx[0x1A0]);
    if (vertex == 0 || index_count == 0 || !EnsureMemory(s)) {
        return;
    }
    const auto program = s.pixel_programs.find(pixel);
    if (program != s.pixel_programs.end() && program->second.info.ok &&
        program->second.code.MatchesGuest()) { // the textures it reads
        std::vector<Gcn::TextureWords> textures;
        std::vector<Gcn::SamplerWords> samplers;
        if (Gcn::ReadResources(program->second.info.resources, &s.sh[Pm4::kShPgmLoPs + 4], &textures, &samplers)) {
            for (size_t i = 0; i < textures.size(); ++i) {
                Textures::Shape shape = Textures::ShapeOf(textures[i]);
                u32 aspect = 0;
                const Target* target = FindTarget(s, shape, &aspect);
                LOG_INFO(kLog, "    texture %zu: %#llx, %ux%u, type %u, data format %u, number format %u, levels "
                               "%u..%u, layers %u+%u, reads %u%u%u%u, %s",
                         i, shape.address, shape.width, shape.height, shape.type, shape.data_format,
                         shape.number_format, shape.first_level, shape.levels, shape.first_layer, shape.layers,
                         shape.select[0], shape.select[1], shape.select[2], shape.select[3],
                         target != nullptr                                   ? "a picture the game draws"
                         : Textures::Kind(textures[i]) == Gcn::kTextureNone ? "NOT USABLE (reads as the stand-in)"
                                                                             : "a texture");
                if (target == nullptr && shape.address >= s.memory_base && shape.address + 32 <= s.memory_base + s.memory_size) {
                    const u8* b = reinterpret_cast<const u8*>(shape.address);
                    LOG_INFO(kLog, "        first bytes in the game's memory: %02x %02x %02x %02x %02x %02x %02x %02x "
                                   "%02x %02x %02x %02x %02x %02x %02x %02x",
                             b[0], b[1], b[2], b[3], b[4], b[5], b[6], b[7], b[8], b[9], b[10], b[11], b[12], b[13],
                             b[14], b[15]);
                }
                const u32* w = textures[i].w;
                LOG_INFO(kLog, "        words %08x %08x %08x %08x %08x %08x %08x %08x", w[0], w[1], w[2], w[3], w[4],
                         w[5], w[6], w[7]);
                if (target == nullptr && shape.width * shape.height <= 64 && shape.address >= s.memory_base &&
                    shape.address + 512 <= s.memory_base + s.memory_size) { // a small table: its first bytes
                    const u32* data = reinterpret_cast<const u32*>(shape.address);
                    for (u32 row = 0; row < 8; ++row) {
                        LOG_INFO(kLog, "        bytes %#x: %08x %08x %08x %08x %08x %08x %08x %08x", 32 * row,
                                 data[8 * row], data[8 * row + 1], data[8 * row + 2], data[8 * row + 3],
                                 data[8 * row + 4], data[8 * row + 5], data[8 * row + 6], data[8 * row + 7]);
                    }
                }
            }
            for (size_t i = 0; i < samplers.size(); ++i) {
                LOG_INFO(kLog, "    sampler %zu: %08x %08x %08x %08x", i, samplers[i].w[0], samplers[i].w[1],
                         samplers[i].w[2], samplers[i].w[3]);
            }
        }
    }
    if (Config::Get().gpu_trace_buffers) { // the buffers the vertex program is handed, with their first words
        const u32* data = &s.sh[0x04C];
        LOG_INFO(kLog, "    vertex user data: %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x "
                       "%08x %08x",
                 data[0], data[1], data[2], data[3], data[4], data[5], data[6], data[7], data[8], data[9],
                 data[10], data[11], data[12], data[13], data[14], data[15]);
        const auto inside = [&s](u64 address, u64 bytes) {
            return (address & 3) == 0 && address >= s.memory_base && address + bytes <= s.memory_base + s.memory_size;
        };
        const auto buffer = [&](const char* where, u32 n, const u32* w) { // a buffer descriptor, if it is one
            const u64 base = w[0] | (static_cast<u64>(w[1] & 0xFF) << 32);
            const u32 stride = (w[1] >> 16) & 0x3FFF;
            if (!inside(base, 4 * 28) || w[2] == 0 || (w[1] & 0xFF00) != 0) {
                return;
            }
            const u32* d = reinterpret_cast<const u32*>(base);
            LOG_INFO(kLog, "    %s %u: buffer at %#llx, stride %u, %u records, format word %08x", where, n, base,
                     stride, w[2], w[3]);
            for (u32 row = 0; row < 4; ++row) {
                LOG_INFO(kLog, "        words %#x: %08x %08x %08x %08x %08x %08x %08x", 7 * row, d[7 * row],
                         d[7 * row + 1], d[7 * row + 2], d[7 * row + 3], d[7 * row + 4], d[7 * row + 5],
                         d[7 * row + 6]);
            }
        };
        for (u32 i = 0; i + 3 < 16; i += 4) {
            buffer("register", i, data + i);
        }
        for (u32 i = 0; i + 1 < 16; ++i) { // a table of descriptors
            const u64 address = data[i] | (static_cast<u64>(data[i + 1] & 0xFFFF) << 32);
            if (!inside(address, 4 * 64)) {
                continue;
            }
            const u32* w = reinterpret_cast<const u32*>(address);
            for (u32 n = 0; n + 3 < 64; n += 4) {
                char where[32];
                std::snprintf(where, sizeof(where), "s%u table, word", i);
                buffer(where, n, w + n);
            }
            std::string words; // as they are, for the descriptors the test above does not take for buffers
            for (u32 n = 0; n < 32; ++n) {
                char part[12];
                std::snprintf(part, sizeof(part), " %08x", w[n]);
                words += part;
            }
            LOG_INFO(kLog, "    s%u table at %#llx, words 0..31:%s", i, address, words.c_str());
        }
    }
    if (index_count <= 6) { // a screen-filling draw: what its pixel program is handed
        const u32* data = &s.sh[0x00C];
        LOG_INFO(kLog, "    pixel user data: %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x "
                       "%08x %08x",
                 data[0], data[1], data[2], data[3], data[4], data[5], data[6], data[7], data[8], data[9],
                 data[10], data[11], data[12], data[13], data[14], data[15]);
        for (u32 i = 0; i + 1 < 16; ++i) { // a register pair that holds an address in the game's memory
            const u64 address = data[i] | (static_cast<u64>(data[i + 1] & 0xFFFF) << 32);
            if ((address & 3) != 0 || address < s.memory_base || address + 4 * 64 > s.memory_base + s.memory_size) {
                continue;
            }
            const u32* w = reinterpret_cast<const u32*>(address);
            for (u32 row = 0; row < 8; ++row) {
                LOG_INFO(kLog, "    s%u points at %#llx, words %#x: %08x %08x %08x %08x %08x %08x %08x %08x", i,
                         address, 8 * row, w[8 * row], w[8 * row + 1], w[8 * row + 2], w[8 * row + 3],
                         w[8 * row + 4], w[8 * row + 5], w[8 * row + 6], w[8 * row + 7]);
            }
            for (u32 n = 0; n + 3 < 64; n += 4) { // buffer descriptors in that table: their first floats
                const u64 base = w[n] | (static_cast<u64>(w[n + 1] & 0xFF) << 32);
                const u32 stride = (w[n + 1] >> 16) & 0x3FFF;
                if (stride == 0 || stride > 256 || w[n + 2] == 0 || w[n + 2] > 64 || (w[n + 3] & 0xFFF) != 0xFAC ||
                    base < s.memory_base || base + 80 > s.memory_base + s.memory_size) {
                    continue;
                }
                const float* f = reinterpret_cast<const float*>(base);
                LOG_INFO(kLog, "    s%u table word %#x, buffer at %#llx: %g %g %g %g | %g %g %g %g | %g %g %g %g | %g %g %g "
                               "%g | %g %g %g %g", i, n, base, f[0], f[1], f[2], f[3], f[4], f[5], f[6], f[7], f[8],
                         f[9], f[10], f[11], f[12], f[13], f[14], f[15], f[16], f[17], f[18], f[19]);
            }
        }
    }
    const u32 index_bytes = s.index_type == 1 ? 4 : 2;
    if (index_address != 0 && (index_address < s.memory_base ||
                               index_address + static_cast<u64>(index_count) * index_bytes >
                                   s.memory_base + s.memory_size)) {
        return;
    }
    const u32 count = index_count < 6000 ? index_count : 6000;
    float low[3] = {1.0e30f, 1.0e30f, 1.0e30f}, high[3] = {-1.0e30f, -1.0e30f, -1.0e30f};
    u32 behind = 0, strange = 0;
    for (u32 i = 0; i < count; ++i) {
        u32 index = i;
        if (index_address != 0) {
            if (index_bytes == 2) {
                u16 value;
                std::memcpy(&value, reinterpret_cast<const void*>(index_address + 2ull * i), 2);
                index = value;
            } else {
                std::memcpy(&index, reinterpret_cast<const void*>(index_address + 4ull * i), 4);
            }
        }
        float position[4];
        float parameters[32][4];
        u32 exported = 0;
        const Gcn::RunReport report = Gcn::RunVertexProgram(vertex, &s.sh[0x04C], index + s.ctx[0x102], 0,
                                                            position, parameters, &exported);
        if (report.status != Gcn::RunStatus::Ok) {
            LOG_INFO(kLog, "    the interpreter cannot run the vertex program (%s)", Gcn::StatusName(report.status));
            return;
        }
        if (i < 6 || count <= 300) {
            LOG_INFO(kLog, "    vertex %u (index %u): %g %g %g %g", i, index, position[0], position[1],
                     position[2], position[3]);
        }
        if (i < 3 && Config::Get().gpu_trace_buffers) { // what it hands the pixel program
            for (u32 n = 0; n < 32; ++n) {
                if (((exported >> n) & 1) != 0) {
                    LOG_INFO(kLog, "        parameter %u: %g %g %g %g", n, parameters[n][0], parameters[n][1],
                             parameters[n][2], parameters[n][3]);
                }
            }
        }
        if (!(position[3] > 0.0f)) {
            ++behind;
            continue;
        }
        for (u32 k = 0; k < 3; ++k) {
            const float value = position[k] / position[3];
            if (std::isnan(value) || std::isinf(value)) {
                ++strange;
                break;
            }
            low[k] = value < low[k] ? value : low[k];
            high[k] = value > high[k] ? value : high[k];
        }
    }
    LOG_INFO(kLog, "    %u vertices looked at: x/w %g..%g, y/w %g..%g, z/w %g..%g; %u with w <= 0, %u not numbers",
             count, low[0], high[0], low[1], high[1], low[2], high[2], behind, strange);
}

// Follows the passes (one log line each in the frame gpu_trace names) and draws.
void Draw(State& s, u64 index_address, u32 index_count) {
    u64 signature = Mix(0xCBF29CE484222325ull, s.ctx[0x00D]);
    for (u32 n = 0; n < kMaxTargets; ++n) {
        const bool used = s.ctx[0x318 + 15 * n] != 0 && ((s.ctx[0x08E] >> (4 * n)) & 0xF) != 0;
        signature = Mix(signature, used ? s.ctx[0x318 + 15 * n] : 0);
    }
    signature = Mix(signature, (s.ctx[0x010] & 3) != 0 ? s.ctx[0x014] : 0);
    if (signature != s.pass_signature || s.pass_number == 0) {
        EndPass(s);
        s.pass_signature = signature;
        s.pass_number += 1;
        s.pass_is_scene = IsScenePass(s);
        s.pass_colours = {};
        s.pass_depth = nullptr;
        if (s.frame == s.moment_frame) { // the moment report: this pass and the pictures it draws into
            char line[256];
            int length = std::snprintf(line, sizeof(line), "pass %u: %ux%u", s.pass_number, s.ctx[0x00D] & 0x7FFF,
                                       (s.ctx[0x00D] >> 16) & 0x7FFF);
            for (u32 n = 0; n < kMaxTargets && length < 200; ++n) {
                if (s.ctx[0x318 + 15 * n] != 0 && ((s.ctx[0x08E] >> (4 * n)) & 0xF) != 0) {
                    length += std::snprintf(line + length, sizeof(line) - length, " c%u=%llx", n,
                                            static_cast<u64>(s.ctx[0x318 + 15 * n]) << 8);
                }
            }
            if ((s.ctx[0x010] & 3) != 0 && length < 200) {
                length += std::snprintf(line + length, sizeof(line) - length, " z=%llx", static_cast<u64>(s.ctx[0x014]) << 8);
            }
            s.moment_draws.append(line, static_cast<size_t>(std::min<int>(length, sizeof(line) - 1)));
            s.moment_draws += '\n';
        }
        if (s.frame == Chosen(s, Config::Get().gpu_trace)) {
            char text[256];
            int length = std::snprintf(text, sizeof(text), "%ux%u", s.ctx[0x00D] & 0x7FFF,
                                       (s.ctx[0x00D] >> 16) & 0x7FFF);
            for (u32 n = 0; n < kMaxTargets; ++n) {
                if (s.ctx[0x318 + 15 * n] != 0 && ((s.ctx[0x08E] >> (4 * n)) & 0xF) != 0 && length < 200) {
                    length += std::snprintf(text + length, sizeof(text) - length, " c%u=%llx", n,
                                            static_cast<u64>(s.ctx[0x318 + 15 * n]) << 8);
                    if ((s.ctx[0x31B + 15 * n] & 0x7FF) != 0 && length < 200) { // not its first layer
                        length += std::snprintf(text + length, sizeof(text) - length, "/layer %u",
                                                s.ctx[0x31B + 15 * n] & 0x7FF);
                    }
                }
            }
            if ((s.ctx[0x010] & 3) != 0 && length < 200) {
                length += std::snprintf(text + length, sizeof(text) - length, " z=%llx",
                                        static_cast<u64>(s.ctx[0x014]) << 8);
                if ((s.ctx[0x002] & 0x7FF) != 0 && length < 200) {
                    length += std::snprintf(text + length, sizeof(text) - length, "/layer %u", s.ctx[0x002] & 0x7FF);
                }
            }
            if (((s.ctx[0x200] >> 3) & 1) != 0 && length < 210) { // the depth bounds test is on
                float low, high;
                std::memcpy(&low, &s.ctx[0x008], 4);
                std::memcpy(&high, &s.ctx[0x009], 4);
                std::snprintf(text + length, sizeof(text) - length, " bounds=%g..%g", low, high);
            }
            s.trace_pass = text;
        }
    }
    const u32 before[7] = {s.frame_draws, s.frame_clears, s.frame_nothing, s.frame_waiting,
                           s.frame_no_vertex, s.frame_no_pixel, s.frame_other};
    const u32 trace_from = Config::Get().gpu_trace_pass;
    const u32 trace_to = Config::Get().gpu_trace_pass_to > trace_from ? Config::Get().gpu_trace_pass_to : trace_from;
    const u64 trace_target = Config::Get().gpu_trace_target;
    const u64 trace_target_to = std::max(Config::Get().gpu_trace_target_to, trace_target + 1);
    const u64 colour_address = static_cast<u64>(s.ctx[0x318]) << 8;
    // gpu_trace_brief: one line a draw, and in every frame gpu_probe_frames covers (to follow a
    // pixel through the draws of a pass over many frames without the whole description of each).
    const bool brief = Config::Get().gpu_trace_brief;
    const u64 first_traced = Chosen(s, Config::Get().gpu_trace);
    const bool traced_frame =
        brief ? first_traced != 0 && s.frame >= first_traced &&
                    s.frame < first_traced + std::max(1u, Config::Get().gpu_probe_frames)
              : s.frame == first_traced;
    const bool traced = (traced_frame && trace_from != 0 && s.pass_number >= trace_from && s.pass_number <= trace_to) ||
                        ((traced_frame || Config::Get().gpu_trace == 0) && trace_target != 0 &&
                         colour_address >= trace_target && colour_address < trace_target_to &&
                         (s.ctx[0x08E] & 0xF) != 0);
    u32 number = 1; // of this draw in its pass
    for (u32 count : s.trace_counts) {
        number += count;
    }
    if (traced && brief) {
        LOG_INFO(kLog, "brief draw %u of pass %u, frame %llu: %u indices at %#llx, %u instances, vs %#llx, ps %#llx, "
                       "depth control %#x, polygon %#x, depth offset %g %g %g, vertex user data %08x %08x %08x %08x",
                 number, s.pass_number, s.frame, index_count, index_address, s.instances,
                 (static_cast<u64>(s.sh[0x048]) << 8) | (static_cast<u64>(s.sh[0x049] & 0xFF) << 40),
                 (static_cast<u64>(s.sh[Pm4::kShPgmLoPs]) << 8) | (static_cast<u64>(s.sh[Pm4::kShPgmLoPs + 1] & 0xFF) << 40),
                 s.ctx[0x200], s.ctx[0x205], F(s.ctx[0x2DF]), F(s.ctx[0x2E0]), F(s.ctx[0x2E1]), s.sh[0x04C], s.sh[0x04D],
                 s.sh[0x04E], s.sh[0x04F]);
    } else if (traced) {
        TraceDraw(s, index_address, index_count, number);
    }
    const u32 skip_from = Config::Get().gpu_skip_pass;
    const u32 skip_to = Config::Get().gpu_skip_pass_to > skip_from ? Config::Get().gpu_skip_pass_to : skip_from;
    if (skip_from != 0 && s.pass_number >= skip_from && s.pass_number <= skip_to) {
        ++s.frame_other;
        return;
    }
    if (Config::Get().gpu_skip_ps != 0 &&
        ((static_cast<u64>(s.sh[Pm4::kShPgmLoPs]) << 8) | (static_cast<u64>(s.sh[Pm4::kShPgmLoPs + 1] & 0xFF) << 40)) ==
            Config::Get().gpu_skip_ps) {
        ++s.frame_other; // gpu_skip_ps: the draws of this pixel program are left out (to find what draws a defect)
        return;
    }
    MarkTime(s, false);
    s.textures.NoteDrawIndices(index_count); // the touch pad prompt: one fingerprint quad or two
    s.moment_shifted = false;
    if (s.frame == s.moment_frame) {
        s.pixel_textures.clear(); // the draw list prints them: a draw that never reaches PixelFor has none
    }
    DrawOne(s, index_address, index_count, number);
    const u32 after[7] = {s.frame_draws, s.frame_clears, s.frame_nothing, s.frame_waiting,
                          s.frame_no_vertex, s.frame_no_pixel, s.frame_other};
    PassWork(s, s.pass_number, false) += after[0] - before[0];
    for (u32 i = 0; i < 7; ++i) {
        s.trace_counts[i] += after[i] - before[i];
    }
    if (s.frame == s.moment_frame) { // the moment report: every draw, one line
        const char* result = after[0] != before[0]   ? "drawn"
                             : after[1] != before[1] ? "a clear"
                             : after[2] != before[2] ? "draws nothing"
                             : after[3] != before[3] ? "LEFT OUT (something was being prepared)"
                             : after[4] != before[4] ? "LEFT OUT (no vertex program)"
                             : after[5] != before[5] ? "LEFT OUT (pixel program not translated)"
                             : after[6] != before[6] ? "LEFT OUT (other)"
                                                     : "nothing counted";
        char line[512];
        const int length = std::snprintf(
            line, sizeof(line), "  %u: %s, %u indices at %#llx, %u instances, primitive %#x, vs %#llx, ps %#llx, depth "
                                "control %#x, polygon %#x, depth offset %g/%g, blend %#x, masks %#x%s; textures:",
            number, result, index_count, index_address, s.instances, s.uconfig[0x242],
            (static_cast<u64>(s.sh[0x048]) << 8) | (static_cast<u64>(s.sh[0x049] & 0xFF) << 40),
            (static_cast<u64>(s.sh[Pm4::kShPgmLoPs]) << 8) | (static_cast<u64>(s.sh[Pm4::kShPgmLoPs + 1] & 0xFF) << 40),
            s.ctx[0x200], s.ctx[0x205], F(s.ctx[0x2E0]), F(s.ctx[0x2E1]), s.ctx[0x1E0], s.ctx[0x08E],
            s.moment_shifted ? (UsesFsr(s) ? ", shifted by FSR" : ", shifted by DLSS") : "");
        s.moment_draws.append(line, static_cast<size_t>(std::min<int>(length, sizeof(line) - 1)));
        if (after[0] != before[0] || after[3] != before[3]) { // what its pixel program read
            // Each texture's format, levels and content key (the key button_icons_find logs), so
            // a prompt picture can be told by its key; one key per address and frame.
            static std::map<u64, u64> keys;
            static u64 keys_frame = ~0ull;
            if (keys_frame != s.frame) {
                keys.clear();
                keys_frame = s.frame;
            }
            for (const Gcn::TextureWords& texture : s.pixel_textures) {
                const Textures::Shape shape = Textures::ShapeOf(texture);
                const auto known = keys.try_emplace(shape.address, 0);
                // Only when asked (moment_keys): the key reads every byte of every texture of the
                // frame, about a second in a city frame, which a player's F8 must not cost.
                if (known.second && Config::Get().moment_keys) {
                    known.first->second = Textures::ContentKey(texture);
                }
                char part[96];
                const int size = std::snprintf(part, sizeof(part), " %llx:%ux%u/f%u/l%u/k%016llx", shape.address,
                                               shape.width, shape.height, shape.data_format, shape.levels,
                                               static_cast<unsigned long long>(known.first->second));
                s.moment_draws.append(part, static_cast<size_t>(std::min<int>(size, sizeof(part) - 1)));
            }
        }
        s.moment_draws += '\n';
        static constexpr const char* kLeft[7] = {
            nullptr, nullptr, nullptr, "was left out while a pipeline, a program or a texture was prepared",
            "was left out: it has no vertex program the port can run", "was left out: its pixel program is not translated",
            "was left out: the port does not draw it (see the log for the kind)"};
        for (u32 i = 3; i < 7; ++i) {
            if (after[i] != before[i]) {
                char text[256];
                std::snprintf(text, sizeof(text), "a draw %s; vs %#llx, ps %#llx", kLeft[i],
                              (static_cast<u64>(s.sh[0x048]) << 8) | (static_cast<u64>(s.sh[0x049] & 0xFF) << 40),
                              (static_cast<u64>(s.sh[Pm4::kShPgmLoPs]) << 8) |
                                  (static_cast<u64>(s.sh[Pm4::kShPgmLoPs + 1] & 0xFF) << 40));
                MomentNote(s, text);
            }
        }
    }
    if (traced) {
        ProbePass(s, number);
    }
    ProbeMemory(s, number);
    s.trace_pixel = (static_cast<u64>(s.sh[Pm4::kShPgmLoPs]) << 8) |
                    (static_cast<u64>(s.sh[Pm4::kShPgmLoPs + 1] & 0xFF) << 40);
    s.trace_vertex = (static_cast<u64>(s.sh[0x048]) << 8) | (static_cast<u64>(s.sh[0x049] & 0xFF) << 40);
}

// The first indirect draw of each kind that is not drawn, noted once.
void NoteIndirectLeft(const char* what) {
    static std::set<std::string> noted;
    if (noted.insert(what).second) {
        LOG_WARN(kLog, "not drawn: %s", what);
    }
}

// DRAW_INDIRECT and DRAW_INDEX_INDIRECT, and their multi forms: the card reads the counts from the
// game's memory at `args`, in its copy, so whatever a compute program wrote there just before is
// used (VkDrawIndirectCommand and VkDrawIndexedIndirectCommand have the PS4's layouts; the first
// vertex and instance in them go to the card's draw, as shadPS4 does, and the registers the PS4
// would also write them to are left alone). `count` draws, `stride` bytes apart (0: one after
// the other).
void DrawIndirect(State& s, bool indexed, u64 args, u32 count, u32 stride) {
    if (count == 0) {
        return;
    }
    if (!indexed && Config::Get().pixel_stores &&
        (s.frame == s.moment_frame || s.frame == Chosen(s, Config::Get().gpu_trace))) {
        const u64 ps = (static_cast<u64>(s.sh[Pm4::kShPgmLoPs]) << 8) |
                       (static_cast<u64>(s.sh[Pm4::kShPgmLoPs + 1] & 0xFF) << 40);
        if (ps != 0 && AnalyzedPixel(s, ps).info.hash == kBokehDrawPixel) {
            LOG_INFO(kLog, "pixel_stores: frame %llu bokeh indirect arguments %#llx, instance count at %#llx",
                     s.frame, args, args + 4);
            if (Config::Get().gpu_trace_buffers && s.frame == Chosen(s, Config::Get().gpu_trace)) {
                Flush(s); // the ordered DMA copy has delivered the counter to this argument word
                u32 arguments[4];
                if (!s.broken && Kernel::Memory::Readable(args, sizeof(arguments))) {
                    std::memcpy(arguments, reinterpret_cast<const void*>(args), sizeof(arguments));
                    LOG_INFO(kLog, "pixel_stores: bokeh arguments after DMA: %u vertices, %u instances, first %u/%u",
                             arguments[0], arguments[1], arguments[2], arguments[3]);
                }
            }
        }
    }
    s.indirect_args = args;
    s.indirect_indexed = indexed;
    s.indirect_count = count;
    s.indirect_stride = stride != 0 ? stride : (indexed ? 20 : 16);
    // The index buffer as far as the game said it reaches; the counts themselves are unknown here.
    Draw(s, indexed ? s.index_base : 0, indexed ? (s.index_max != 0 ? s.index_max : 1) : 1);
    s.indirect_args = 0;
}

// A draw inside an open occlusion query (OcclusionDump): a slot of the pool, begun on the batch
// being recorded, inside the draw's scope. ~0u: no query open, or no slot free. The first draw
// names the query.
u32 BeginOcclusion(State& s, u64 vertex, u64 pixel, u64 target) {
    if (s.occlusion_run == 0 || s.occlusion_pool == VK_NULL_HANDLE || s.occlusion_next >= kOcclusionSlots) {
        return ~0u;
    }
    State::OcclusionRun& run = s.occlusion_runs[s.occlusion_run];
    if (run.query == 0) {
        run.query = Mix(Mix(Mix(Mix(0xCBF29CE484222325ull, s.occlusion_block), vertex), pixel), target);
    }
    const u32 slot = s.batch * kOcclusionSlots + s.occlusion_next++;
    s.batches[s.batch].occlusion.push_back({slot, s.occlusion_run});
    ++run.waiting;
    NoteCommand(s.commands, kRecBeginQuery,
                RecQuery{s.occlusion_pool, slot, s.g->occlusion_precise ? VK_QUERY_CONTROL_PRECISE_BIT : 0u});
    ++s.occlusion_draws;
    return slot;
}

// A draw asked for a picture (drawn or left out): settles what the frame before left open.
void NoteAsked(State& s, Target& target) {
    if (target.asked_in_frame == s.frame) {
        return;
    }
    if (target.left_out_then != 0 && target.asked_in_frame + 1 != s.frame) {
        s.waiting_lost += target.left_out_then; // the game let a frame pass without drawing into it
        if (s.waiting_lost_notes < 200) {
            ++s.waiting_lost_notes;
            LOG_INFO(kLog, "frame %llu: %u draws into the picture at %#llx (%ux%u, %s, Vulkan format %d) were left "
                           "out in frame %llu while their pipeline was made, and the game next drew into it %llu "
                           "frames later",
                     s.frame, target.left_out_then, target.address, target.width, target.height,
                     target.depth ? "depth" : "colour", static_cast<int>(target.format), target.asked_in_frame,
                     s.frame - target.asked_in_frame);
        }
    }
    target.left_out_then = 0;
    target.asked_in_frame = s.frame;
}

// A draw is left out because a helper is still making its program or its pipeline.
void NoteWaiting(State& s, const Scope& scope, u32 cause) {
    ++s.frame_waiting;
    ++s.waiting_draws;
    ++s.waiting_cause[cause];
    ++s.frame_waiting_cause[cause];
    Target* target = scope.depth;
    for (u32 n = kMaxTargets; n-- != 0;) {
        target = scope.colours[n] != nullptr ? scope.colours[n] : target;
    }
    if (target != nullptr) {
        NoteAsked(s, *target);
        ++target->left_out_then;
    }
}

// gpu_target_memo: the pictures the draw before drew into, and the registers that named them.
// ColourTarget and DepthTarget find the same pictures for the same registers as long as no picture
// was added, listed at another address or grown (State::target_changes); the first call of the two
// did whatever they do besides (a new picture, more layers, the stencil's address), so taking its
// answer leaves nothing out. Nearly every draw draws into the pictures of the draw before.
struct TargetMemo {
    static constexpr u32 kWords = 3 * kMaxTargets + 6;
    bool valid = false;
    u64 changes = 0;
    u32 colour_mode = 0, width = 0, height = 0;
    u32 registers[kWords] = {};
    Scope scope;
    std::array<VkFormat, kMaxTargets> formats{};
    bool any_colour = false;
    // The registers ColourTarget and DepthTarget read, and those that say which of them run.
    static void Read(const State& s, u32* out) {
        for (u32 n = 0; n < kMaxTargets; ++n) {
            out[3 * n] = s.ctx[0x318 + 15 * n];     // address
            out[3 * n + 1] = s.ctx[0x31B + 15 * n]; // layers
            out[3 * n + 2] = s.ctx[0x31C + 15 * n]; // format
        }
        out[3 * kMaxTargets] = s.ctx[0x08E]; // the targets written
        out[3 * kMaxTargets + 1] = s.ctx[0x010];
        out[3 * kMaxTargets + 2] = s.ctx[0x011];
        out[3 * kMaxTargets + 3] = s.ctx[0x014];
        out[3 * kMaxTargets + 4] = s.ctx[0x015];
        out[3 * kMaxTargets + 5] = s.ctx[0x002];
    }
};

// dof_ps4_step (task 43): the game's far depth of field blurs its half-size copy of the scene with a
// 7-tap program (`0x10ece0fa00` in the city), along x and then y, stepping by words 6 and 7 of the
// draw's constant buffer: one texel of the half-size picture, 1/960 and 1/540 at the PS4's 1920x1080.
// With the scene drawn smaller (DLSS Balanced: 1112x624) the game writes 1/556 and 1/312, so the blur
// reaches 1.73 times as far across the screen as on the PS4. That buffer is the draw's own, inside
// the command buffer the game handed over (each blur draw has its own, and nothing else reads it).
// Here, before the draw asks for its memory, a step of k texels of the smaller picture becomes k
// texels of the PS4's 960x540: in texture coordinates the same part of the screen as on the PS4. The
// program is known by its code (548 bytes with its description, FNV-1a 64 0xade36c1fdb4dabd2), not by
// its address, which changes from run to run.
bool IsDofBlur(u64 address) {
    constexpr u32 kBytes = 548;
    constexpr u64 kHash = 0xade36c1fdb4dabd2ull;
    if (CodeBytes(address) != kBytes) {
        return false;
    }
    const u8* code = reinterpret_cast<const u8*>(address);
    u64 hash = 0xCBF29CE484222325ull;
    for (u32 i = 0; i < kBytes; ++i) {
        hash = (hash ^ code[i]) * 0x100000001B3ull;
    }
    return hash == kHash;
}

void Ps4DofStep(State& s, bool pixel_validated) {
    static const bool on = Config::Get().dof_ps4_step && Config::Get().render_scene_height != 0 &&
                           Config::Get().render_height == 0;
    if (!on) {
        return;
    }
    const u64 address = (static_cast<u64>(s.sh[Pm4::kShPgmLoPs]) << 8) |
                        (static_cast<u64>(s.sh[Pm4::kShPgmLoPs + 1] & 0xFF) << 40);
    if (address == 0) {
        return;
    }
    const auto found = s.pixel_programs.find(address);
    if (found == s.pixel_programs.end() || (!pixel_validated && !found->second.code.MatchesGuest())) {
        return;
    }
    PixelProgram& program = found->second;
    if (program.dof_blur == 0) {
        program.dof_blur = IsDofBlur(address) ? 1 : 2;
        if (program.dof_blur == 1) {
            LOG_INFO(kLog, "dof_ps4_step: the depth of field's blur is the pixel program at %#llx", address);
        }
    }
    if (program.dof_blur != 1) {
        return;
    }
    // The scene's size as the linker gave it to the game (PatchSceneSize), and its half.
    const u32 scene_height = Config::Get().render_scene_height & ~7u;
    const u32 scene_width = (scene_height * 16 / 9 + 7) & ~7u;
    if (scene_height == 0 || scene_height >= kHeight) {
        return;
    }
    const float half[2] = {static_cast<float>(scene_width / 2), static_cast<float>(scene_height / 2)};
    const float ps4_half[2] = {static_cast<float>(kWidth / 2), static_cast<float>(kHeight / 2)};
    // The constant buffer: user data 12..15 of the pixel program (its descriptor's base, 48 bits).
    const u32* data = &s.sh[Pm4::kShPgmLoPs + 4];
    const u64 base = data[12] | (static_cast<u64>(data[13] & 0xFFFF) << 32);
    if ((base & 3) != 0 || base < s.memory_base || base + 32 > s.memory_base + s.memory_size) {
        return;
    }
    float* step = reinterpret_cast<float*>(base + 24);
    // The values this wrote there last: not rewritten again (at Quality the scale is 2/3, so a
    // rewritten step of 3k texels is a whole number again; twelfth review, R6).
    static std::unordered_map<u64, std::array<float, 2>> written;
    if (const auto was = written.find(base);
        was != written.end() && std::memcmp(was->second.data(), step, sizeof(float) * 2) == 0) {
        return;
    }
    bool changed = false;
    for (u32 i = 0; i < 2; ++i) {
        const float texels = step[i] * half[i]; // the game's step in texels of its half-size picture
        const float whole = std::round(texels);
        if (!std::isfinite(step[i]) || step[i] == 0.0f || whole < 1.0f || whole > 16.0f ||
            std::fabs(texels - whole) > 1e-3f) {
            continue; // zero (the other direction), or not a whole number of texels: left as it is
        }
        const float was = step[i];
        step[i] = whole / ps4_half[i];
        changed = true;
        static u32 said = 0;
        if (said < 4) {
            ++said;
            LOG_INFO(kLog, "dof_ps4_step: frame %llu, the blur's step %s %g (%g texels of %g) is now %g (as on the PS4's %g)",
                     s.frame, i == 0 ? "x" : "y", was, whole, half[i], step[i], ps4_half[i]);
        }
    }
    if (changed) {
        NoteWrite(base + 24, 8); // reaches the card's copy with this batch
        if (written.size() >= 64) { // the game's constant buffers come from a ring: old places are gone
            written.clear();
        }
        written[base] = {step[0], step[1]};
    }
}

void DrawOne(State& s, u64 index_address, u32 index_count, u32 moment_draw) {
    if (s.broken) {
        return;
    }
    EndCopyRun(s);
    u64 mark = Tick(s);
    const auto part = [&](u32 n) { // gpu_times: the time since the last call goes to part n
        const u64 now = Tick(s);
        s.part_ticks[n] += now - mark;
        mark = now;
    };
    // What the draw goes into.
    const u32 render_control = s.ctx[0x000];
    const u32 colour_mode = (s.ctx[0x202] >> 4) & 7;
    const u32 width = s.ctx[0x00D] & 0x7FFF, height = (s.ctx[0x00D] >> 16) & 0x7FFF;
    if (width == 0 || height == 0 || width > kLargestSide || height > kLargestSide || colour_mode > 1) {
        ++s.frame_other; // no draw area, or a colour operation that is not drawing (resolve, ...)
        return;
    }
    Scope scope;
    PipelineKey key;
    bool any_colour = false;
    static TargetMemo memo;
    static const bool memo_on = Config::Get().gpu_target_memo;
    u32 registers[TargetMemo::kWords];
    if (memo_on) {
        TargetMemo::Read(s, registers);
    }
    ++s.pace_target_asks;
    if (memo_on && memo.valid && memo.changes == s.target_changes && memo.colour_mode == colour_mode &&
        memo.width == width && memo.height == height &&
        std::memcmp(memo.registers, registers, sizeof(registers)) == 0) {
        scope = memo.scope;
        key.formats = memo.formats;
        any_colour = memo.any_colour;
        ++s.pace_target_reused;
    } else {
        memo.valid = false;
        for (u32 n = 0; n < kMaxTargets && colour_mode == 1; ++n) {
            if (s.ctx[0x318 + 15 * n] == 0 || ((s.ctx[0x08E] >> (4 * n)) & 0xF) == 0 ||
                ((s.ctx[0x31C + 15 * n] >> 2) & 0x1F) == 0) { // no address, nothing written, or no format
                continue;
            }
            scope.colours[n] = ColourTarget(s, n, width, height, &scope.layers[n]);
            if (scope.colours[n] == nullptr) {
                ++s.frame_other;
                return;
            }
            key.formats[n] = scope.colours[n]->format;
            any_colour = true;
        }
        if ((s.ctx[0x010] & 3) != 0 && s.ctx[0x014] != 0) {
            scope.depth = DepthTarget(s, width, height, &scope.depth_layer);
            if (scope.depth == nullptr) {
                ++s.frame_other;
                return;
            }
        }
        if (memo_on) { // the answer, for a draw after this one whose registers name the same pictures
            memo.valid = true;
            memo.changes = s.target_changes;
            memo.colour_mode = colour_mode;
            memo.width = width;
            memo.height = height;
            std::memcpy(memo.registers, registers, sizeof(registers));
            memo.scope = scope;
            memo.formats = key.formats;
            memo.any_colour = any_colour;
        }
    }
    // DLSS: a draw over the scene goes into DLSS's picture at the finished picture's size (UpscalerOverlay).
    bool overlay = false;
    if (s.upscaler_scene != nullptr && scope.colours[0] == s.upscaler_scene && scope.colours[1] == nullptr &&
        (render_control & 3) == 0 && Host::Upscaler::Ready(s.upscaler) && !s.upscaler_off &&
        UpscalerOverlay(s, index_count, index_address)) {
        Target* depth = scope.depth != nullptr ? OverlayDepth(s, *scope.depth, scope.depth_layer) : nullptr;
        if (scope.depth == nullptr || depth != nullptr) {
            overlay = true;
            scope.colours[0] = s.upscaler_output.get();
            scope.layers[0] = 0;
            scope.depth = depth;
            scope.depth_layer = 0;
            s.upscaler_overlay_frame = s.frame;
        }
    }
    if (scope.depth != nullptr && (s.ctx[0x200] & 4) != 0 && (render_control & 3) == 0 && !overlay) {
        s.upscaler_depth_written_frame = s.frame; // a 3D scene is drawn in this frame
    }
    const u32 depth_control = scope.depth != nullptr ? s.ctx[0x200] : 0;
    if (scope.depth != nullptr && (render_control & 3) != 0) {
        // The draw is the game's way of clearing the depth picture (and the stencil values).
        if (!s.recording) {
            BeginRecording(s);
        }
        if (scope.depth->fresh) {
            EndScope(s);
            ClearFresh(Direct(s), *scope.depth);
        }
        Scope only_depth;
        only_depth.depth = scope.depth;
        only_depth.depth_layer = scope.depth_layer;
        if (!s.in_scope || !(only_depth == s.scope)) {
            BeginScope(s, only_depth);
        }
        VkClearAttachment clear{};
        clear.aspectMask = ((render_control & 1) != 0 ? VK_IMAGE_ASPECT_DEPTH_BIT : 0) |
                           ((render_control & 2) != 0 ? VK_IMAGE_ASPECT_STENCIL_BIT : 0);
        clear.clearValue.depthStencil = VkClearDepthStencilValue{F(s.ctx[0x00B]), s.ctx[0x00A] & 0xFF};
        const VkClearRect area{ScissorOf(s, scope.depth->width, scope.depth->height), 0, 1};
        if (area.rect.extent.width != 0 && area.rect.extent.height != 0) {
            Vk::vkCmdClearAttachments(Direct(s), 1, &clear, 1, &area);
        }
        scope.depth->written = ++s.draw_counter;
        scope.depth->written_in_frame = s.frame;
        s.pass_depth = scope.depth;
        ++s.recorded_draws;
        ++s.frame_clears;
        return;
    }
    // A draw that writes neither colour nor depth nor stencil only prepares the depth picture
    // for reading on the PS4's GPU; unless an occlusion query is open: then it is the game's test
    // of how much of a shape the depth picture hides (OcclusionDump), and the card counts it.
    const bool occlusion_test = s.occlusion_block != 0 && scope.depth != nullptr;
    bool pixel_stores = false;
    if (!any_colour && !occlusion_test &&
        (scope.depth == nullptr || ((depth_control & 1) == 0 && (depth_control & 6) != 6))) {
        if (scope.depth == nullptr && Config::Get().pixel_stores) {
            const u64 address = (static_cast<u64>(s.sh[Pm4::kShPgmLoPs]) << 8) |
                                (static_cast<u64>(s.sh[Pm4::kShPgmLoPs + 1] & 0xFF) << 40);
            pixel_stores = address != 0 && AnalyzedPixel(s, address).info.hash == kBokehPixel;
        }
        if (!pixel_stores) {
            ++s.frame_nothing;
            return;
        }
        if (!s.g->fragment_stores) {
            static bool noted = false;
            if (!noted) {
                noted = true;
                LOG_WARN(kLog, "pixel_stores: the card lacks fragment stores and atomics or formatless image writes");
            }
            ++s.frame_other;
            return;
        }
    }
    bool quads = false;
    bool expanded_quads = false; // an indirect draw of quads made into triangles (ExpandIndirectQuads)
    switch (s.uconfig[0x242]) {
    case 4: key.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST; break;
    case 5: key.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN; break;
    case 6: key.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP; break;
    case 0x13: // quads: one quad without an index buffer is a fan; a list becomes two triangles each
        if (s.indirect_args != 0) { // the card makes the triangles from counts only it knows
            if (!ExpandIndirectQuads(s, index_address, s.index_type == 1 ? 4 : 2)) {
                ++s.frame_indirect_left;
                NoteIndirectLeft(s.indirect_indexed ? "an indirect draw of quads with an index buffer"
                                                    : "an indirect draw of quads without an index buffer");
                ++s.frame_other;
                return;
            }
            key.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
            expanded_quads = true;
            break;
        }
        if (index_count == 4 && index_address == 0) {
            key.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN;
        } else if (index_count >= 4 && index_count % 4 == 0 && index_count / 4 * 6 <= kQuadIndexWords / 2) {
            quads = true; // indices made into the quad buffer, freed when nothing reads them (FinishAll)
            key.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
        } else {
            ++s.frame_other;
            return;
        }
        break;
    default:
        ++s.frame_other;
        return;
    }

    if (quads) {
        if (s.quad_indices == VK_NULL_HANDLE) {
            void* data = nullptr;
            if (!CreateHostBuffer(s, 4ull * kQuadIndexWords, VK_BUFFER_USAGE_INDEX_BUFFER_BIT, &s.quad_indices,
                                  &data)) {
                ++s.frame_other;
                return;
            }
            s.quad_index_data = static_cast<u32*>(data);
        }
        if (s.quad_index_used + index_count / 4 * 6 > QuadIndexLimit(s)) {
            Flush(s); // the draws recorded so far still read their indices from the buffer
        }
    }
    DrawCall draw;
    draw.program = (static_cast<u64>(s.sh[Pm4::kShPgmLoVs]) << 8) |
                   (static_cast<u64>(s.sh[Pm4::kShPgmLoVs + 1] & 0xFF) << 40);
    draw.user_data = &s.sh[0x04C];
    draw.index_address = index_address;
    draw.index_count = index_count;
    draw.index_bytes = s.index_type == 1 ? 4 : 2;
    draw.index_offset = static_cast<s32>(s.ctx[0x102]);
    const float x_scale = F(s.ctx[0x10F]), x_offset = F(s.ctx[0x110]);
    const float y_scale = F(s.ctx[0x111]), y_offset = F(s.ctx[0x112]);
    const float z_scale = F(s.ctx[0x113]), z_offset = F(s.ctx[0x114]);
    if (index_count == 0 || draw.program == 0 || !(x_scale > 0.0f) || y_scale == 0.0f || !EnsureMemory(s)) {
        ++s.frame_other;
        return;
    }
    if (index_address != 0 &&
        (index_address < s.memory_base ||
         index_address + static_cast<u64>(index_count) * draw.index_bytes > s.memory_base + s.memory_size)) {
        ++s.frame_other;
        return;
    }
    const u64 indirect_bytes = static_cast<u64>(s.indirect_stride) * (s.indirect_count - 1) +
                               (s.indirect_indexed ? 20 : 16);
    if (s.indirect_args != 0 && ((s.indirect_args & 3) != 0 || (s.indirect_stride & 3) != 0 ||
                                 (s.indirect_indexed && index_address == 0) || s.indirect_args < s.memory_base ||
                                 s.indirect_args + indirect_bytes > s.memory_base + s.memory_size)) {
        ++s.frame_indirect_left;
        NoteIndirectLeft("an indirect draw whose arguments or indices are outside the memory the card sees");
        ++s.frame_other;
        return;
    }
    part(0);
    // What the draw's programs can read of the game's memory has to be current in the card's copy:
    // guessed here from their user data, or (gpu_touch_analysed) taken from their analysis once
    // the programs are known, below. gpu_touch_audit does both and only counts the other one.
    static const bool touch_analysed = Config::Get().gpu_touch_analysed;
    static const bool touch_audit = Config::Get().gpu_touch_audit;
    if (!touch_analysed || touch_audit) {
        TouchFrom(s, draw.user_data, touch_analysed ? kSideOther : kSideReal);
        TouchFrom(s, &s.sh[Pm4::kShPgmLoPs + 4], touch_analysed ? kSideOther : kSideReal);
    }
    if (index_address != 0) {
        AskRange(s, index_address, static_cast<u64>(index_count) * draw.index_bytes);
    }
    if (s.indirect_args != 0) {
        AskRange(s, s.indirect_args, indirect_bytes);
    }
    part(1);
    const u32 clip_control = s.ctx[0x204];
    const bool z_minus_w_to_w = ((clip_control >> 19) & 1) == 0;
    if (z_minus_w_to_w && !s.g->depth_clip_control && !s.clip_warned) {
        s.clip_warned = true;
        LOG_WARN(kLog, "the game's clip space has z from -w to w and this card cannot be asked for "
                       "that: the near half of the depth range is cut off");
    }
    const VertexVariant* vertex = VertexFor(s, draw, scope, z_minus_w_to_w);
    part(2);
    if (vertex == nullptr || s.broken) {
        ++s.frame_no_vertex;
        return;
    }
    if (vertex->state.load(std::memory_order_acquire) != kTranslated) {
        NoteWaiting(s, scope, 0); // a helper is translating it (gpu_translate_ahead)
        return;
    }
    Gcn::ShaderConstants constants{};
    std::memcpy(constants.vertex_user_data, draw.user_data, sizeof(constants.vertex_user_data));
    constants.memory_base = static_cast<u32>(s.memory_base);
    constants.memory_last_word = static_cast<u32>(s.memory_size / 4 - 1);
    // The user clip plane 0 (PA_CL_CLIP_CNTL bit 0, plane in PA_CL_UCP_0_X..W): the game's water
    // reflections cut what lies under the water with it. Planes 1 to 5 are not carried over (noted
    // once); a plane meant only to cull whole triangles (bit 17) clips here.
    if ((clip_control & 1) != 0) {
        for (u32 i = 0; i < 4; ++i) {
            constants.clip_plane[i] = s.ctx[0x16F + i];
        }
    }
    if ((clip_control & 0x3E) != 0) {
        static bool noted = false;
        if (!noted) {
            noted = true;
            LOG_INFO(kLog, "a draw enables user clip planes %#x; only plane 0 is carried over", clip_control & 0x3F);
        }
    }
    static thread_local std::vector<TextureUse> uses_room; // kept from draw to draw: no allocation
    std::vector<TextureUse>& uses = uses_room;
    uses.clear();
    const bool stand_in = !pixel_stores && Config::Get().gpu_stand_in && IsScenePass(s);
    bool textures_waiting = false;
    static const bool tracing = Config::Get().texture_timeline;
    if (tracing) {
        ++s.traced_draw;
        s.textures.BeginDraw();
    }
    VertexTextureSlots(s, &constants, &uses, &textures_waiting);
    // DLSS: a draw of the scene is shifted by part of a pixel (UpscalerJitter), and its textures are
    // read a little sharper.
    float jitter[2] = {};
    const bool jittered = Host::Upscaler::Ready(s.upscaler) && UpscalerJitter(s, scope, index_address, index_count, depth_control, jitter);
    s.moment_shifted = jittered;
    if (Host::Upscaler::Ready(s.upscaler) && scope.colours[0] != nullptr && scope.colours[0]->format == VK_FORMAT_R16G16_SFLOAT &&
        UpscalerScene(s, *scope.colours[0]) && scope.depth != nullptr) {
        static bool noted = false; // the motion pass is not shifted: does it test the shifted depth?
        if (!noted) {
            noted = true;
            LOG_INFO(kLog, "%s: the motion pass's depth control is %#x (test %u, write %u, function %u)",
                     UpscalerName(s), depth_control,
                     (depth_control >> 1) & 1, (depth_control >> 2) & 1, (depth_control >> 4) & 7);
        }
    }
    // DLSS: the motion pass draws the moving objects again, without the shift (its vectors stay
    // free of it), but tests them against the depth the shifted scene left (greater or equal, no
    // write). On a slanted surface part of an object's pixels then failed, another part with each
    // place of the shift: holes in the motion picture that moved from frame to frame, and DLSS made
    // the clothes of the people flicker (owner, 28/11/2026, the infirmary's cut-scene). Such a draw
    // is moved toward the camera by the depth one pixel's step covers (SetDrawState): the shift is at
    // most half a pixel each way, so its own surface passes again, as without DLSS. Proof on the
    // owner's cut-scene (gpu_save_motion): without it whole sleeves and parts of the shirt were
    // missing from the motion picture, in other places every frame; with it the picture is whole.
    s.motion_depth_bias = 0;
    if (Host::Upscaler::Ready(s.upscaler) && !s.upscaler_off && Config::Get().dlss_motion_depth_bias && s.upscaler_jitter_frame == s.frame &&
        scope.colours[0] != nullptr && scope.colours[0]->format == VK_FORMAT_R16G16_SFLOAT &&
        UpscalerScene(s, *scope.colours[0]) && scope.depth != nullptr && scope.depth->address == s.upscaler_scene_depth &&
        (depth_control & 2) != 0 && (depth_control & 4) == 0) {
        const u32 function = (depth_control >> 4) & 7; // 1 less, 3 less or equal, 4 greater, 6 greater or equal
        s.motion_depth_bias = function == 4 || function == 6 ? 1 : function == 1 || function == 3 ? -1 : 0;
        static bool noted = false;
        if (!noted) {
            noted = true;
            LOG_INFO(kLog, "DLSS: the motion pass's object draws are moved %s by one pixel's depth step (depth control "
                           "%#x), so the shifted scene's depth does not cut holes in the motion picture",
                     s.motion_depth_bias > 0 ? "up" : s.motion_depth_bias < 0 ? "down" : "nowhere (an equal test)",
                     depth_control);
        }
    }
    s.sampler_bias = jittered ? s.upscaler_texture_bias : 0;
    const PixelVariant* pixel =
        stand_in ? nullptr : PixelFor(s, *vertex, scope, &constants, &uses, &textures_waiting, pixel_stores);
    s.sampler_bias = 0;
    part(3);
    if (s.broken) {
        return;
    }
    if ((pixel != nullptr && pixel->state.load(std::memory_order_acquire) != kTranslated) || textures_waiting) {
        // A helper is translating it, or putting a texture's pixels in order.
        if (tracing && textures_waiting) {
            s.textures.DrawResult(s.traced_draw, true);
        }
        NoteWaiting(s, scope, pixel != nullptr && pixel->state.load(std::memory_order_acquire) != kTranslated ? 1 : 2);
        return;
    }
    // dlss_steady_bloom: the bloom's first draw reads the running mean of the lit scene instead of the
    // lit scene (SteadyMean). That draw: one triangle, after the motion pass, that reads the lit scene
    // (a float picture of the scene's size) into the bloom's first picture, which is 480x270 whatever
    // the scene's size (measured at four scene sizes). Nothing else is taken for it: the motion
    // blur's copies are half the scene, and a scene of exactly 960x540 would make that 480x270 too,
    // which the sizes DLSS uses (720, 624, 536 and 360 lines) never are.
    constexpr u32 kBloomWidth = 480, kBloomHeight = 270;
    static const bool steady_bloom = Config::Get().dlss_steady_bloom != 0;
    if (steady_bloom && pixel != nullptr && index_count == 3 && index_address == 0 &&
        s.upscaler_motion_frame == s.frame && s.upscaler_motion != nullptr && s.upscaler_depth != nullptr &&
        Host::Upscaler::Ready(s.upscaler) && !s.upscaler_off && scope.colours[0] != nullptr && scope.colours[1] == nullptr &&
        scope.colours[0]->format == VK_FORMAT_R16G16B16A16_SFLOAT) {
        const Target& to = *scope.colours[0];
        for (const TextureUse& use : uses) {
            Target* lit = use.target;
            if (lit == nullptr || lit->format != VK_FORMAT_R16G16B16A16_SFLOAT || !UpscalerScene(s, *lit) ||
                lit->width != s.upscaler_depth->width || lit->height != s.upscaler_depth->height ||
                to.width != kBloomWidth || to.height != kBloomHeight) {
                continue;
            }
            Target* mean = SteadyMean(s, *lit);
            if (mean != nullptr) {
                for (u32 i = 0; i < Gcn::kMaxProgramTextures; ++i) {
                    for (const auto& [key, view] : lit->texture_views) {
                        if (view.slot != 0 && constants.texture_slot[i] == view.slot) {
                            const u32 slot = SlotWithKey(s, *mean, key);
                            if (slot != 0) {
                                constants.texture_slot[i] = static_cast<u16>(slot);
                            }
                            break;
                        }
                    }
                }
            }
            break;
        }
    }
    // dlss_steady_focus: the depth of field's first draw reads the running mean of the lit scene
    // too. That draw: one triangle into a picture of half the scene's size, after the motion pass,
    // that reads the lit scene (a float picture of the scene's size) and a second picture. It takes
    // the mean of each 2x2 of the scene weighed by depth, so a light smaller than a pixel, drawn in
    // one place of the jitter's round only, made a large blurred patch in that one frame: the blink
    // the owner circled beside the Poem Tree (26/11/2026; docs/dlss.md).
    static const bool steady_focus = steady_bloom && Config::Get().dlss_steady_focus;
    if (steady_focus && pixel != nullptr && index_count == 3 && index_address == 0 &&
        s.upscaler_motion_frame == s.frame && s.upscaler_motion != nullptr && s.upscaler_depth != nullptr &&
        Host::Upscaler::Ready(s.upscaler) && !s.upscaler_off && scope.colours[0] != nullptr && scope.colours[1] == nullptr &&
        scope.depth == nullptr && uses.size() == 2 &&
        scope.colours[0]->format == VK_FORMAT_R16G16B16A16_SFLOAT) {
        const Target& to = *scope.colours[0];
        // The other picture it reads is the scene's depth (or a copy of its size that is not the
        // motion picture): only the depth of field's first draw reads exactly these two (tenth
        // review, R1; pixel program 0x10ece11400 in the city).
        bool depth_too = false;
        for (const TextureUse& use : uses) {
            depth_too = depth_too || (use.target != nullptr && use.target != s.upscaler_motion &&
                                      use.target->format != VK_FORMAT_R16G16B16A16_SFLOAT &&
                                      use.target->width == s.upscaler_depth->width &&
                                      use.target->height == s.upscaler_depth->height);
        }
        for (const TextureUse& use : uses) {
            Target* lit = use.target;
            if (!depth_too || lit == nullptr || lit->format != VK_FORMAT_R16G16B16A16_SFLOAT ||
                !UpscalerScene(s, *lit) || lit->width != s.upscaler_depth->width || lit->height != s.upscaler_depth->height ||
                to.width != lit->width / 2 || to.height != lit->height / 2) {
                continue;
            }
            Target* mean = SteadyMean(s, *lit, 1);
            if (mean != nullptr) {
                for (u32 i = 0; i < Gcn::kMaxProgramTextures; ++i) {
                    for (const auto& [key, view] : lit->texture_views) {
                        if (view.slot != 0 && constants.texture_slot[i] == view.slot) {
                            const u32 slot = SlotWithKey(s, *mean, key);
                            if (slot != 0) {
                                constants.texture_slot[i] = static_cast<u16>(slot);
                            }
                            break;
                        }
                    }
                }
            }
            break;
        }
    }
    // At native size the game's resolve can share its target with the HUD. Use the tone-map draw
    // (full-size linear scene plus 480x270 bloom into RGBA8) and process its result before its next
    // consumer. When FXAA is kept, let the single-input full-size resolve consume it first.
    Target* native_colour = nullptr;
    if (UsesFsr(s) && Host::Upscaler::NativeFsr()) {
        if (s.upscaler_off && s.upscaler_retry) {
            UpscalerTryAgain(s);
        }
        Target* target = scope.colours[0];
        const bool full_colour = pixel != nullptr && index_count == 3 && index_address == 0 &&
                                 target != nullptr && scope.colours[1] == nullptr && target->width == kWidth &&
                                 target->height == kHeight && target->format == VK_FORMAT_R8G8B8A8_UNORM;
        Target* pending = s.fsr_native_frame == s.frame ? s.fsr_native_colour : nullptr;
        const auto reads = [&](auto matches) {
            return std::any_of(uses.begin(), uses.end(), [&](const auto& use) {
                return use.target != nullptr && matches(*use.target);
            });
        };
        const bool reads_pending = pending != nullptr && reads([&](const Target& t) { return &t == pending; });
        if (pending != nullptr && (target == pending || reads_pending)) {
            if (!Config::Get().dlss_skip_fxaa && reads_pending && full_colour && target != pending &&
                uses.size() == 1) {
                native_colour = target;
            } else if (RunUpscaler(s, *pending, kWidth, kHeight)) {
                CopyForReading(s, *s.upscaler_output, *pending);
            }
            s.fsr_native_colour = nullptr;
        } else if (full_colour && s.upscaler_motion_frame == s.frame && s.upscaler_frame != s.frame &&
                   reads([](const Target& t) {
                       return t.width == kWidth && t.height == kHeight && t.format == VK_FORMAT_R16G16B16A16_SFLOAT;
                   }) &&
                   reads([](const Target& t) { return t.width == kWidth / 4 && t.height == kHeight / 4; })) {
            native_colour = target;
        }
    }

    // The game's last pass (docs/dlss.md): one triangle over a 1920x1080 picture that reads one
    // smaller picture, the scene, which it scales up (render_scene_height; the PS4 Pro's path). Only
    // noted once per run and per size; with DLSS (RunUpscaler) it reads DLSS's picture instead.
    // The scene's width is the linker's (render_scene_height): 16:9 rounded up to a multiple of 8.
    static const bool scene_smaller = Config::Get().render_scene_height != 0;
    if (scene_smaller && pixel != nullptr && index_count == 3 && index_address == 0 && uses.size() == 1 &&
        scope.colours[0] != nullptr && scope.colours[1] == nullptr && scope.colours[0]->width == kWidth &&
        scope.colours[0]->height == kHeight && uses[0].target != nullptr && uses[0].target->width < kWidth &&
        uses[0].target->height < kHeight &&
        uses[0].target->width == ((uses[0].target->height * 16 / 9 + 7) & ~7u)) {
        static std::set<u64> noted;
        const u64 size = (static_cast<u64>(uses[0].target->width) << 32) | uses[0].target->height;
        s.upscaler_scene = uses[0].target;
        const bool drawn_over = s.upscaler_overlay_frame == s.frame && s.upscaler_overlay_on && s.upscaler_output != nullptr;
        UpscalerTryAgain(s); // a stopped DLSS, when its next try is due
        if (!Host::Upscaler::Ready(s.upscaler) && !s.upscaler_off) {
            // The bridge did not come up: the game's own anti-aliasing, and no more shifting of the
            // scene's draws for a DLSS that does not run (Secundario's review of 998cacc); tried again.
            UpscalerStop(s, true, L"DLSS did not start:\nthe game's own anti-aliasing for now");
        }
        if (Host::Upscaler::Ready(s.upscaler) &&
            (RunUpscaler(s, *uses[0].target, scope.colours[0]->width, scope.colours[0]->height) || drawn_over)) {
            Target& scene = *uses[0].target;
            if (!s.recording) {
                BeginRecording(s);
            }
            EndScope(s);
            MoveTo(Direct(s), *s.upscaler_output, ReadLayout(*s.upscaler_output));
            for (u32 i = 0; i < Gcn::kMaxProgramTextures; ++i) {
                for (const auto& [key, view] : scene.texture_views) {
                    if (view.slot != 0 && constants.texture_slot[i] == view.slot) {
                        // DLSS's picture instead of the scene, through a view of the same shape
                        const u32 slot = SlotWithKey(s, *s.upscaler_output, key);
                        if (slot != 0) {
                            constants.texture_slot[i] = static_cast<u16>(slot);
                        }
                        break;
                    }
                }
            }
        }
        if (noted.insert(size).second) {
            LOG_INFO(kLog, "frame %llu: the game's last pass (pixel program %#llx) scales the scene at %#llx (%ux%u) "
                           "up to the picture at %#llx (%ux%u): where %s goes",
                     s.frame, (static_cast<u64>(s.sh[Pm4::kShPgmLoPs]) << 8) |
                                  (static_cast<u64>(s.sh[Pm4::kShPgmLoPs + 1] & 0xFF) << 40),
                     uses[0].target->address, uses[0].target->width, uses[0].target->height,
                     scope.colours[0]->address, kWidth, kHeight, UpscalerName(s));
        }
    }
    if (pixel == nullptr && (any_colour || pixel_stores) && !stand_in) {
        ++s.frame_no_pixel; // the draw needs the pixel program for its outputs
        return;
    }
    Ps4DofStep(s, pixel != nullptr);
    if (touch_analysed || touch_audit) { // the programs are known now: what they read
        AskProgram(s, s.vertex_resources, draw.user_data, touch_analysed ? kSideReal : kSideOther);
        if (pixel != nullptr) {
            AskProgram(s, s.pixel_resources, &s.sh[Pm4::kShPgmLoPs + 4], touch_analysed ? kSideReal : kSideOther);
        }
        part(1); // "asking for memory", as the guess above
    }

    key.vertex = vertex;
    key.pixel = pixel;
    key.stand_in = stand_in;
    key.depth = scope.depth != nullptr;
    key.depth_clamp = s.g->depth_clamp && ((clip_control >> 26) & 3) != 0;
    key.z_minus_w_to_w = z_minus_w_to_w;
    bool first = true;
    for (u32 n = 0; n < kMaxTargets; ++n) {
        if (scope.colours[n] == nullptr) {
            continue;
        }
        const u32 mask = (s.ctx[0x08E] >> (4 * n)) & 0xF;
        // The stand-in writes one colour: it goes to the first target, the others stay as they are.
        if (stand_in ? first : (pixel->targets & (1u << n)) != 0) {
            key.write_mask |= (stand_in ? 0xFu : mask) << (4 * n);
        }
        if (!stand_in && !(pixel != nullptr && pixel->debug) && ((s.ctx[0x1E0 + n] >> 30) & 1) != 0) {
            key.blend[n] = s.ctx[0x1E0 + n] & 0x7FFFFFFF;
        }
        first = false;
    }
    // Most draws (about 3 in 4 in the city) use the pipeline of the draw before: the same key needs
    // no search of the tree (gpu_pipeline_memo). The map's entries never move or go away.
    Pipeline* found = nullptr;
    if (s.last_pipeline != nullptr && Config::Get().gpu_pipeline_memo && key == s.last_pipeline_key) {
        found = s.last_pipeline;
    } else {
        auto at = s.pipelines.find(key);
        if (at == s.pipelines.end()) {
            at = s.pipelines.try_emplace(key).first;
            const u64 content = PipelineContentHash(key);
            const auto [shared, added] = SharedPipeline(s, content, &at->second);
            const bool ready = !added && at->second.state.load(std::memory_order_acquire) == Pipeline::kReady;
            if (ready) {
                s.shared_ready.fetch_add(1, std::memory_order_relaxed);
            }
            if (added && pixel_stores) {
                PublishPipeline(s, *shared, MakePipeline(s, key));
            } else if (added) {
                QueuePipeline(s, Job{shared, key, content});
            }
            const u64 pixel_address = pixel != nullptr ? (static_cast<u64>(s.sh[Pm4::kShPgmLoPs]) << 8) |
                                                             (static_cast<u64>(s.sh[Pm4::kShPgmLoPs + 1] & 0xFF) << 40)
                                                       : 0;
            NoteRecipe(s, key, ready, draw.program, pixel_address);
        }
        found = &at->second;
        s.last_pipeline = found;
        s.last_pipeline_key = key;
    }
    const u8 state = found->state.load(std::memory_order_acquire);
    if (state != Pipeline::kReady) {
        if (state == Pipeline::kWaiting) {
            NoteWaiting(s, scope, 3);
        } else {
            ++s.frame_other;
        }
        return;
    }
    for (u32 n = 0; n < kMaxTargets; ++n) {
        if (scope.colours[n] != nullptr) {
            NoteAsked(s, *scope.colours[n]);
        }
    }
    if (scope.depth != nullptr) {
        NoteAsked(s, *scope.depth);
    }
    const VkPipeline pipeline = found->pipeline.load(std::memory_order_relaxed);
    part(4);

    PixelStoreDraw store;
    VkRect2D store_area{};
    if (pixel_stores) {
        if (!PreparePixelStores(s, *pixel, constants, store)) {
            ++s.frame_other;
            return;
        }
        store_area = ScissorOf(s, std::min(width, store.picture->width), std::min(height, store.picture->height));
        if (store_area.extent.width == 0 || store_area.extent.height == 0) {
            ++s.frame_nothing;
            return;
        }
    }
    if (!s.recording) {
        BeginRecording(s);
    }
    // A change of the pictures drawn into starts a new pass.
    Scope targets_only = scope;
    targets_only.depth_read_only = false;
    if (!(targets_only == s.pass_targets)) {
        s.pass_targets = targets_only;
        ++s.pass;
    }
    // The pictures the draw reads as textures have to be in the layout for reading; one that is
    // also drawn into is read from a copy made when the pass starts using it that way.
    s.pass_reads.clear();
    for (const TextureUse& use : uses) {
        Target& target = *use.target;
        if (!use.while_drawn && use.target != scope.depth) {
            s.pass_reads.push_back(use.target); // for gpu_probe after a draw
        }
        if (use.while_drawn && FeedbackLoop(s, target)) {
            // Read in place: the picture goes into the layout for that before the scope starts.
            if (target.layout != VK_IMAGE_LAYOUT_ATTACHMENT_FEEDBACK_LOOP_OPTIMAL_EXT) {
                EndScope(s);
                ClearFresh(Direct(s), target);
                MoveTo(Direct(s), target, VK_IMAGE_LAYOUT_ATTACHMENT_FEEDBACK_LOOP_OPTIMAL_EXT);
            }
        } else if (use.while_drawn) {
            if (target.copied_in_pass != s.pass) {
                CopyForReading(s, target, *target.copy);
                target.copied_in_pass = s.pass;
            }
        } else if (use.target == scope.depth) {
            scope.depth_read_only = true;
        } else if (target.fresh || target.layout != ReadLayout(target)) {
            EndScope(s);
            ClearFresh(Direct(s), target);
            MoveTo(Direct(s), target, ReadLayout(target));
        }
    }
    ComputeBarrier(s); // what the dispatches before it wrote
    for (u32 n = 0; n <= kMaxTargets; ++n) {
        Target* target = n < kMaxTargets ? scope.colours[n] : scope.depth;
        if (target != nullptr && target->fresh) {
            EndScope(s);
            ClearFresh(Direct(s), *target);
        }
    }
    if (pixel_stores) {
        EndScope(s);
        if (store.reads_own_picture) {
            CopyForReading(s, *store.picture, *store.picture->copy);
            store.picture->copied_in_pass = 0; // later attachment feedback may need a new copy
        }
        ClearFresh(Direct(s), *store.picture);
        MoveTo(Direct(s), *store.picture, VK_IMAGE_LAYOUT_GENERAL);
        MoveTo(Direct(s), s.written_stand_in, VK_IMAGE_LAYOUT_GENERAL, false);
        BeginScope(s, scope, {static_cast<u32>(store_area.offset.x) + store_area.extent.width,
                              static_cast<u32>(store_area.offset.y) + store_area.extent.height});
        Vk::vkCmdBindDescriptorSets(Direct(s), VK_PIPELINE_BIND_POINT_GRAPHICS, s.layout, 2, 1,
                                    &store.written_set, 0, nullptr);
    } else if (!s.in_scope || !(scope == s.scope)) {
        BeginScope(s, scope);
    }
    s.pass_colours = scope.colours;
    s.pass_depth = scope.depth;
    for (u32 n = 0; n < kMaxTargets; ++n) {
        if (scope.colours[n] != nullptr) {
            scope.colours[n]->written = s.draw_counter + 1;
            scope.colours[n]->written_in_frame = s.frame;
            if (scope.colours[n]->address == Config::Get().gpu_show) {
                s.shown = scope.colours[n];
            }
        }
    }
    if (scope.colours[0] != nullptr) {
        s.last_colour = scope.colours[0];
    }
    if (scope.depth != nullptr && !scope.depth_read_only) {
        scope.depth->written = s.draw_counter + 1;
        scope.depth->written_in_frame = s.frame;
    }
    ++s.draw_counter;

    SetDrawState(s, scope);
    // The game's viewport maps clip space to pixels as scale * coordinate + offset.
    const auto unit = [](float value) { return !(value > 0.0f) ? 0.0f : value > 1.0f ? 1.0f : value; };
    VkViewport viewport{};
    viewport.x = x_offset - x_scale;
    viewport.y = y_offset - y_scale;
    viewport.width = 2.0f * x_scale;
    viewport.height = 2.0f * y_scale;
    viewport.minDepth = unit(z_minus_w_to_w ? z_offset - z_scale : z_offset);
    viewport.maxDepth = unit(z_offset + z_scale);
    float overlay_x = 1.0f, overlay_y = 1.0f; // a draw over the scene at the full size: its area grows
    if (overlay) {
        overlay_x = static_cast<float>(kWidth) / static_cast<float>(width);
        overlay_y = static_cast<float>(kHeight) / static_cast<float>(height);
        viewport.x *= overlay_x;
        viewport.y *= overlay_y;
        viewport.width *= overlay_x;
        viewport.height *= overlay_y;
    }
    if (jittered) {
        viewport.x += jitter[0];
        viewport.y += jitter[1];
    }
    if (!s.view_is_set || std::memcmp(&viewport, &s.set_viewport, sizeof(viewport)) != 0) {
        NoteCommand(s.commands, kRecViewport, viewport);
        s.set_viewport = viewport;
    }
    VkRect2D scissor = pixel_stores ? store_area : ScissorOf(s, width, height);
    if (overlay) {
        const s32 x0 = static_cast<s32>(std::floor(static_cast<float>(scissor.offset.x) * overlay_x));
        const s32 y0 = static_cast<s32>(std::floor(static_cast<float>(scissor.offset.y) * overlay_y));
        const s32 x1 = static_cast<s32>(std::ceil(static_cast<float>(scissor.offset.x + static_cast<s32>(scissor.extent.width)) * overlay_x));
        const s32 y1 = static_cast<s32>(std::ceil(static_cast<float>(scissor.offset.y + static_cast<s32>(scissor.extent.height)) * overlay_y));
        scissor.offset = VkOffset2D{x0, y0};
        scissor.extent = VkExtent2D{static_cast<u32>(std::min<s32>(x1, static_cast<s32>(kWidth)) - x0), static_cast<u32>(std::min<s32>(y1, static_cast<s32>(kHeight)) - y0)};
    }
    if (!s.view_is_set || std::memcmp(&scissor, &s.set_scissor, sizeof(scissor)) != 0) {
        NoteCommand(s.commands, kRecScissor, scissor);
        s.set_scissor = scissor;
    }
    s.view_is_set = true;
    if (s.frame == s.moment_frame && Config::Get().moment_texture_slots) {
        for (u32 i = 0; i < s.vertex_texture_count; ++i) {
            const State::VertexTexture& f = s.vertex_found[i];
            AppendSlotBinding(s, "vs", draw.program, moment_draw, i, constants.vertex_texture_slot[i], f.kind,
                              f.target != nullptr, s.vertex_descriptors[i], s.vertex_textures[i]);
        }
        if (pixel != nullptr) {
            const u64 ps = (static_cast<u64>(s.sh[Pm4::kShPgmLoPs]) << 8) |
                           (static_cast<u64>(s.sh[Pm4::kShPgmLoPs + 1] & 0xFF) << 40);
            for (u32 i = 0; i < s.pixel_textures.size(); ++i) {
                AppendSlotBinding(s, "ps", ps, moment_draw, i, constants.texture_slot[i], pixel->texture_kinds[i],
                                  (s.pixel_target_mask & (1u << i)) != 0, s.pixel_descriptors[i], s.pixel_textures[i]);
            }
        }
    }
    NotePush(s.commands, s.layout, &constants, sizeof(constants));
    ++s.pace_recorded;
    if (pipeline != s.set_pipeline) {
        NoteCommand(s.commands, kRecPipeline, pipeline);
        const PipelineKey& was = s.set_key;
        const u32 reason = s.set_pipeline == VK_NULL_HANDLE                                  ? 4
                           : key.vertex != was.vertex && key.pixel != was.pixel             ? 0
                           : key.vertex != was.vertex                                       ? 5
                           : key.pixel != was.pixel                                         ? 6
                           : key.blend != was.blend || key.write_mask != was.write_mask     ? 1
                           : key.topology != was.topology                                   ? 2
                           : key.formats != was.formats || key.depth != was.depth           ? 3
                                                                                            : 4;
        ++s.pace_bind_reasons[reason];
        s.set_key = key;
        s.set_pipeline = pipeline;
        ++s.pace_pipeline_binds;
    }
    const u32 instances = s.instances == 0 ? 1 : s.instances;
    const u64 pixel_program = (static_cast<u64>(s.sh[Pm4::kShPgmLoPs]) << 8) |
                              (static_cast<u64>(s.sh[Pm4::kShPgmLoPs + 1] & 0xFF) << 40);
    const u64 target_address = scope.colours[0] != nullptr ? scope.colours[0]->address
                               : scope.depth != nullptr    ? scope.depth->address
                                                           : 0;
    const u32 occlusion_slot = BeginOcclusion(s, draw.program, pixel_program, target_address);
    if (expanded_quads) {
        // The triangles BuildQuadProgram made: from its indices, or from the fixed pattern.
        NoteCommand(s.commands, kRecIndex, RecIndex{s.quad_draw_indexed ? s.quad_scratch : s.quad_pattern, 0, VK_INDEX_TYPE_UINT32});
        for (const u32 word : s.quad_draw_args) {
            NoteCommand(s.commands, kRecDrawIndexedIndirect, RecIndirect{s.quad_scratch, 4ull * word, 1, 20});
        }
        ++s.frame_indirect;
    } else if (s.indirect_args != 0) {
        const VkDeviceSize at = s.indirect_args - s.memory_base;
        // Several draws in one call only when the card can; else one call each.
        const u32 calls = s.g->multi_draw_indirect ? 1 : s.indirect_count;
        const u32 per_call = s.g->multi_draw_indirect ? s.indirect_count : 1;
        if (s.indirect_indexed) {
            NoteCommand(s.commands, kRecIndex, RecIndex{s.memory, index_address - s.memory_base,
                                                        draw.index_bytes == 4 ? VK_INDEX_TYPE_UINT32 : VK_INDEX_TYPE_UINT16});
        }
        for (u32 n = 0; n < calls; ++n) {
            const VkDeviceSize from = at + static_cast<VkDeviceSize>(n) * s.indirect_stride;
            if (s.indirect_indexed) {
                NoteCommand(s.commands, kRecDrawIndexedIndirect, RecIndirect{s.memory, from, per_call, s.indirect_stride});
            } else {
                NoteCommand(s.commands, kRecDrawIndirect, RecIndirect{s.memory, from, per_call, s.indirect_stride});
            }
        }
        ++s.frame_indirect;
    } else if (quads) {
        // The card has no quads: every four indices (the game's, or 0, 1, 2... without an index
        // buffer) become the two triangles 0 1 2 and 0 2 3, in an index buffer of our own.
        const u32 count = index_count / 4 * 6;
        u32* out = s.quad_index_data + s.quad_index_used;
        for (u32 q = 0; q < index_count / 4; ++q) {
            u32 corner[4];
            for (u32 k = 0; k < 4; ++k) {
                const u32 i = 4 * q + k;
                if (index_address == 0) {
                    corner[k] = i;
                } else if (draw.index_bytes == 4) {
                    std::memcpy(&corner[k], reinterpret_cast<const void*>(index_address + 4ull * i), 4);
                } else {
                    u16 small;
                    std::memcpy(&small, reinterpret_cast<const void*>(index_address + 2ull * i), 2);
                    corner[k] = small;
                }
            }
            const u32 list[6] = {corner[0], corner[1], corner[2], corner[0], corner[2], corner[3]};
            std::memcpy(out + 6ull * q, list, sizeof(list));
        }
        NoteCommand(s.commands, kRecIndex, RecIndex{s.quad_indices, 4ull * s.quad_index_used, VK_INDEX_TYPE_UINT32});
        NoteCommand(s.commands, kRecDrawIndexed, RecDrawIndexed{count, instances, 0, draw.index_offset});
        s.quad_index_used += count;
    } else if (index_address != 0) {
        NoteCommand(s.commands, kRecIndex, RecIndex{s.memory, index_address - s.memory_base,
                                                    draw.index_bytes == 4 ? VK_INDEX_TYPE_UINT32 : VK_INDEX_TYPE_UINT16});
        NoteCommand(s.commands, kRecDrawIndexed, RecDrawIndexed{index_count, instances, 0, draw.index_offset});
    } else {
        NoteCommand(s.commands, kRecDraw, RecDraw{index_count, instances, static_cast<u32>(draw.index_offset)});
    }
    if (occlusion_slot != ~0u) {
        NoteCommand(s.commands, kRecEndQuery, RecQuery{s.occlusion_pool, occlusion_slot, 0});
    }
    CloseRecordSlot(); // the draw's notes are complete: replayed now, or by the helper
    if (pixel_stores) {
        EndScope(s);
        VkMemoryBarrier barrier{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        barrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
        barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT |
                                VK_ACCESS_INDIRECT_COMMAND_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT |
                                VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_HOST_READ_BIT;
        Vk::vkCmdPipelineBarrier(Direct(s), VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                                 VK_PIPELINE_STAGE_ALL_COMMANDS_BIT | VK_PIPELINE_STAGE_HOST_BIT, 0,
                                 1, &barrier, 0, nullptr, 0, nullptr);
        s.batch_writes = true;
        if (s.memory != s.host_memory) {
            s.copy_back.insert(s.copy_back.end(), store.ranges.begin(), store.ranges.end());
            for (const auto& [at, end] : store.ranges) { // (start, end)
                MakeResident(s, at, end - at, false, "pixel stores"); // gpu_mirror_sparse
            }
        }
        store.picture->written = s.draw_counter;
        store.picture->written_in_frame = s.frame;
    }
    // A vertex program that writes memory (Gcn::SetVertexStores; the game's 63DC0A0C keeps a
    // number per vertex that each draw reads, changes and writes back): what it wrote into the
    // card's copy goes back to the game's pages after the batch, as a dispatch's does (Dispatch),
    // through the pieces it flagged; without that, the next look at those pages (SyncMemory) would
    // put the game's older words back over it.
    if (s.vertex_resources != nullptr &&
        (!s.vertex_resources->written_buffers.empty() || s.vertex_resources->written_unknown)) {
        s.batch_writes = true; // the game may read what it wrote once it is told the batch has run
        s.batch_unknown = s.batch_unknown || s.vertex_resources->written_unknown;
        if (s.memory != s.host_memory && !s.vertex_resources->written_unknown) {
            std::vector<std::array<u32, 4>> buffers;
            std::vector<Gcn::TextureWords> unused_textures; // ReadResources clears both lists: they must exist
            std::vector<Gcn::SamplerWords> unused_samplers;
            if (Gcn::ReadResources(*s.vertex_resources, draw.user_data, &unused_textures, &unused_samplers, &buffers)) {
                const std::vector<std::pair<u64, u64>> back = WrittenRanges(s, buffers);
                s.copy_back.insert(s.copy_back.end(), back.begin(), back.end());
                for (const auto& [at, end] : back) { // (start, end)
                    MakeResident(s, at, end - at, false, "a vertex program's writes"); // gpu_mirror_sparse
                }
            } else {
                static bool noted = false;
                if (!noted) {
                    noted = true;
                    LOG_WARN(kLog, "vertex program %#llx writes memory through a buffer whose descriptor could "
                                   "not be read: what it writes stays on the card", draw.program);
                }
            }
        }
    }
    if (tracing) {
        s.textures.DrawResult(s.traced_draw, false);
    }
    ++s.recorded_draws;
    ++s.frame_draws;
    s.frame_stand_in += stand_in ? 1 : 0;
    s.recorded.push_back({draw.program, pixel_program, target_address});
    if (native_colour != nullptr) {
        s.fsr_native_colour = native_colour;
        s.fsr_native_frame = s.frame;
    }
    part(5);
}

// A texture a compute program writes that no draw has drawn into: a picture made for it.
Target* NewWritten(State& s, const Textures::Shape& shape) {
    if (shape.format == VK_FORMAT_UNDEFINED || shape.width > kLargestSide || shape.height > kLargestSide ||
        shape.levels == 0 || shape.levels > 15) {
        return nullptr;
    }
    Target& target = s.targets.emplace_back();
    target.address = shape.address;
    target.width = shape.width;
    target.height = shape.height;
    target.layers = shape.type == 13 || shape.type == 11 ? shape.first_layer + shape.layers : 1;
    target.levels = shape.levels;
    target.format = shape.format;
    target.general = true;
    target.swap = OrderWrittenThrough(shape);
    if (!CreateTargetImage(s, &target)) {
        return nullptr;
    }
    s.by_address[shape.address].push_back(&target);
    ++s.target_changes;
    LOG_INFO(kLog, "a compute program writes the texture at %#llx: %ux%u, %u level(s), Vulkan format %d, "
                   "component order %u",
             shape.address, shape.width, shape.height, shape.levels, static_cast<int>(shape.format),
             target.swap);
    return &target;
}

// The view of one level of a picture for writing by a compute program.
VkImageView WrittenView(State& s, Target& target, u32 level) {
    level = level < target.levels ? level : 0;
    VkImageView& view = target.written_views[level];
    if (view == VK_NULL_HANDLE) {
        VkImageViewCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        info.image = target.image;
        info.viewType = VK_IMAGE_VIEW_TYPE_2D_ARRAY;
        info.format = target.format;
        info.subresourceRange = VkImageSubresourceRange{VK_IMAGE_ASPECT_COLOR_BIT, level, 1, 0, target.layers};
        Check(s, Vk::vkCreateImageView(s.g->device, &info, nullptr, &view), "vkCreateImageView");
    }
    return view;
}

VkDescriptorSet WrittenSet(State& s, const std::array<VkImageView, Gcn::kStorageSlots>& views) {
    const auto found = s.written_sets.find(views);
    if (found != s.written_sets.end()) {
        return found->second;
    }
    VkDescriptorSet set = VK_NULL_HANDLE;
    VkDescriptorSetAllocateInfo allocate{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    allocate.descriptorPool = s.written_pool;
    allocate.descriptorSetCount = 1;
    allocate.pSetLayouts = &s.written_layout;
    if (Vk::vkAllocateDescriptorSets(s.g->device, &allocate, &set) != VK_SUCCESS) {
        return VK_NULL_HANDLE;
    }
    VkDescriptorImageInfo images[Gcn::kStorageSlots] = {};
    for (u32 n = 0; n < Gcn::kStorageSlots; ++n) {
        images[n].imageView = views[n];
        images[n].imageLayout = VK_IMAGE_LAYOUT_GENERAL;
    }
    VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    write.dstSet = set;
    write.descriptorCount = Gcn::kStorageSlots;
    write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
    write.pImageInfo = images;
    Vk::vkUpdateDescriptorSets(s.g->device, 1, &write, 0, nullptr);
    s.written_sets[views] = set;
    return set;
}

// The current compute program at this address. The usual case is the most recently used code.
ComputeProgram& AnalyzedCompute(State& s, u64 address) {
    auto& versions = s.compute_programs[address];
    for (auto at = versions.rbegin(); at != versions.rend(); ++at) {
        if ((*at)->code.MatchesGuest()) {
            std::swap(*at, versions.back());
            return *versions.back();
        }
    }
    auto fresh = std::make_unique<ComputeProgram>();
    fresh->info = Gcn::AnalyzeProgram(address, &fresh->code);
    if (!fresh->info.ok) {
        LOG_WARN(kLog, "compute program at %#llx is not translated: %s", address, fresh->info.error.c_str());
        DumpRefused("cs", address);
        ++s.compute_failed;
    }
    return *versions.emplace_back(std::move(fresh));
}

// What a compute program's translation depends on that the shader registers `sh` say, all but
// the kinds of its textures.
Gcn::ComputeSetup ComputeSetupOf(const u32* sh, const ComputeProgram& program) {
    Gcn::ComputeSetup setup{};
    setup.wave_votes = Config::Get().gpu_wave_votes;
    for (u32 k = 0; k < 3; ++k) {
        setup.threads[k] = (sh[Pm4::kShComputeNumThreadX + k] & 0xFFFF) != 0 ? sh[Pm4::kShComputeNumThreadX + k] & 0xFFFF
                                                                             : 1;
    }
    const u32 resources = sh[Pm4::kShComputeRsrc1 + 1];
    setup.group_number_axes = (resources >> 7) & 7;
    setup.first_system_register = (resources >> 1) & 0x1F;
    setup.shared_words = ((resources >> 15) & 0x1FF) * 128;
    if (setup.shared_words > 8192) {
        setup.shared_words = 8192;
    }
    // Programs whose 64 threads read what the others stored with no barrier, counting on the
    // PS4's wave running them in one step (ComputeSetup::lockstep): A16FA93A sorts the particles
    // of a group, pass after pass between two buffers (shadPS4 PR #5310: flickering particles on
    // cards whose subgroups are narrower than 64).
    constexpr u32 kLockstepPrograms[] = {0xA16FA93Au};
    setup.lockstep = setup.threads[0] * setup.threads[1] * setup.threads[2] == 64 &&
                     std::find(std::begin(kLockstepPrograms), std::end(kLockstepPrograms), program.info.hash) !=
                         std::end(kLockstepPrograms);
    return setup;
}

// Looking ahead (Foresee): a dispatch of a compute program in a command buffer the game has just
// handed over. A program with no textures (its translation then depends only on the registers)
// that no run has made yet is made by the helpers from now on, together with the other new ones
// of the buffer, instead of one after the other when the walk reaches each.
// `soon`: the game is about to dispatch it (the helpers take it before anything else); false: it
// was found in the game's memory (TakeScanned) and may never run, so it waits behind the draws.
void ForeseeDispatch(State& s, const u32* sh, bool soon = true) {
    const u64 address = (static_cast<u64>(sh[Pm4::kShComputePgmLo]) << 8) |
                        (static_cast<u64>(sh[Pm4::kShComputePgmLo + 1] & 0xFF) << 40);
    if (address == 0 || !Config::Get().gpu_shader_cache || Config::Get().shader_dump) {
        return;
    }
    ComputeProgram& program = AnalyzedCompute(s, address);
    if (!program.info.ok || !program.info.resources.textures.empty()) {
        return;
    }
    // Every combination of the current code and registers once.
    const u64 seen = (static_cast<u64>(sh[Pm4::kShComputeRsrc1 + 1]) << 48) ^
                     (static_cast<u64>(sh[Pm4::kShComputeNumThreadX] & 0x3FF) << 20) ^
                     (static_cast<u64>(sh[Pm4::kShComputeNumThreadX + 1] & 0x3FF) << 30) ^
                     (static_cast<u64>(sh[Pm4::kShComputeNumThreadX + 2] & 0x3FF) << 40);
    if (!program.foreseen.insert(seen).second) {
        return;
    }
    const u32 code_bytes = CodeBytes(address);
    if (code_bytes == 0) {
        return;
    }
    std::vector<u8> record =
        RecordOf(address, ComputeSetupOf(sh, program), reinterpret_cast<const u8*>(address), code_bytes);
    const u64 hash = RecordHash(record);
    if (s.prepared.count(hash) != 0) {
        return; // prepared at start, made before, or already on its way
    }
    auto p = std::make_unique<Prepared>();
    p->hash = hash;
    p->record = std::move(record);
    Prepared* const job = s.prepared.emplace(hash, std::move(p)).first->second.get();
    job->scanned = !soon;
    ++(soon ? s.foreseen_queued : s.scan_queued);
    StartHelpers(s);
    AcquireSRWLockExclusive(&s.jobs_lock);
    if (soon) {
        s.foresee_jobs.push_back(job); // the game needs it in a moment: before anything else
    } else {
        s.prepare_jobs.push_back(job); // some day, maybe: behind the pipelines of draws
    }
    ReleaseSRWLockExclusive(&s.jobs_lock);
    WakeConditionVariable(&s.jobs_wake);
}

// ---- compute programs found before their first use ----------------------------------------------
//
// A compute program's pipeline takes the driver from a few tenths of a second to over a second
// the first time, and a dispatch cannot be left out, so the game stops: every new effect (a
// power's smoke, an explosion) froze the picture the first time it showed. The game itself knows
// all its compute programs long before it runs them: when it loads a scene it fills a record
// for each, the seven registers a dispatch sets:
//   PGM_LO (the code's address / 256), PGM_HI (0), RSRC1, RSRC2, threads along x, y, z
// which is everything a translation depends on for a program that reads no textures. So the
// pages the game writes (SyncMemory has their list anyway) are looked through, on a thread of
// their own, for seven words like that whose first one leads to the code of a compute program;
// the game's thread hands each to ForeseeDispatch, and the helpers make the pipelines while the
// scene is still loading. By the time the effect shows, its programs are ready.

// Whether the code of a compute program starts at `code`: its first instruction, and its
// description (kind 4, compute) where that instruction says it is. The page may be gone.
bool StartsComputeProgram(u64 code) {
    __try {
        const u32* words = reinterpret_cast<const u32*>(code);
        if (words[0] != 0xBEEB03FFu || words[1] >= (1u << 20)) {
            return false;
        }
        const u8* description = reinterpret_cast<const u8*>(code + (static_cast<u64>(words[1]) + 1) * 8);
        u32 kind = 0;
        std::memcpy(&kind, description + 8, 4);
        return std::memcmp(description, "OrbShdr", 7) == 0 && ((kind >> 2) & 0xF) == 4;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// Looks through [start, end) for records of compute programs; up to `room` go to `found`.
// `next` receives where to go on (the end, unless the room ran out). A page that went away ends
// the look at this range.
u32 ScanForRecords(u64 start, u64 end, u64 low, u64 high, u32 (*found)[7], u32 room, u64* next) {
    u32 count = 0;
    *next = end;
    __try {
        for (u64 at = start; at + 28 <= end; at += 4) {
            const u32* w = reinterpret_cast<const u32*>(at);
            if (w[1] != 0 || w[4] - 1 >= 1024 || w[5] - 1 >= 1024 || w[6] - 1 >= 1024) {
                continue; // nearly everything ends here
            }
            const u64 code = static_cast<u64>(w[0]) << 8;
            if (code < low || code + 64 > high || w[4] * w[5] * w[6] > 4096 || !StartsComputeProgram(code)) {
                continue;
            }
            if (count == room) {
                *next = at;
                break;
            }
            std::memcpy(found[count++], w, 28);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    return count;
}

// Counts the descriptions of compute programs in [start, end) that `seen` does not hold yet (by
// address): new code the game has just loaded. A page that went away ends the look.
u32 ScanForCode(u64 start, u64 end, u64* places, u32 room) {
    u32 count = 0;
    __try {
        for (u64 at = start; at + 12 <= end && count < room; at += 4) {
            const u32* w = reinterpret_cast<const u32*>(at);
            // "OrbS", "hdr" and a version; then the kind in bits 2..5 (4: compute)
            if (w[0] == 0x5362724Fu && (w[1] & 0x00FFFFFFu) == 0x00726468u && ((w[2] >> 2) & 0xF) == 4) {
                places[count++] = at;
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    return count;
}

// The scanner's thread. The records lie in the memory the game keeps for itself (the card never
// sees it, so SyncMemory has no list of its written pages), and a record may be filled before
// its code is loaded. So: the pages the game wrote in the card's part of the memory are looked
// through for the descriptions of compute programs; when new code has shown up, all of the
// game's own memory is looked through for records a little later (a quarter of a second, then a
// second, then three more, in case the records come after the code), which takes about 0.2 s of
// this thread per gigabyte and a half. Every ten seconds once more, in case something was missed.
DWORD WINAPI ProgramScanner(void*) {
    SetThreadDescription(GetCurrentThread(), L"program scanner");
    State& s = GetState();
    LARGE_INTEGER frequency;
    QueryPerformanceFrequency(&frequency);
    std::set<std::array<u32, 7>> handed; // each record once
    std::set<u64> code_seen;             // descriptions of compute programs, by address
    std::vector<std::pair<u64, u64>> ranges;
    constexpr u32 kRoom = 1024;
    static u32 found[kRoom][7];
    static u64 places[kRoom];
    constexpr u64 kNever = ~0ull;
    u64 new_code_at = kNever, last_pass = 0;
    u32 passes_since_code = 3;
    for (;;) {
        AcquireSRWLockExclusive(&s.scan_lock);
        if (s.scan_ranges.empty()) {
            SleepConditionVariableSRW(&s.scan_wake, &s.scan_lock, 250, 0);
        }
        ranges.swap(s.scan_ranges);
        ReleaseSRWLockExclusive(&s.scan_lock);
        LARGE_INTEGER begin, done;
        QueryPerformanceCounter(&begin);
        const u64 low = s.memory_base, high = s.memory_base + s.memory_size;
        u64 bytes = 0;
        bool new_code = false;
        for (const auto& [start, end] : ranges) {
            bytes += end - start;
            const u64 stop = end + 8 < high ? end + 8 : high;
            for (u64 at = start; at + 12 <= stop;) {
                const u32 count = ScanForCode(at, stop, places, kRoom);
                for (u32 i = 0; i < count; ++i) {
                    new_code = code_seen.insert(places[i]).second || new_code;
                }
                at = count == kRoom ? places[kRoom - 1] + 4 : stop;
            }
        }
        ranges.clear();
        const u64 now = GetTickCount64();
        if (new_code) {
            new_code_at = now;
            passes_since_code = 0;
        }
        // When the game's own memory is due: 250 ms, 1250 ms and 4250 ms after the last new code,
        // and every ten seconds.
        static constexpr u64 kAfter[3] = {250, 1250, 4250};
        const bool after_code = passes_since_code < 3 && new_code_at != kNever &&
                                now >= new_code_at + kAfter[passes_since_code];
        if (low != 0 && (after_code || now >= last_pass + 10000)) {
            passes_since_code += after_code ? 1 : 0;
            last_pass = now;
            u32 records = 0;
            u64 at = AddrSpace::kArenaBase;
            const u64 arena_end = AddrSpace::kArenaBase + AddrSpace::kArenaSize;
            while (at < arena_end) {
                MEMORY_BASIC_INFORMATION place{};
                if (VirtualQuery(reinterpret_cast<const void*>(at), &place, sizeof(place)) == 0) {
                    break;
                }
                const u64 region = reinterpret_cast<u64>(place.BaseAddress);
                u64 region_end = region + place.RegionSize;
                region_end = region_end < arena_end ? region_end : arena_end;
                const bool readable = place.State == MEM_COMMIT && (place.Protect & (PAGE_NOACCESS | PAGE_GUARD)) == 0;
                if (readable && !(region >= low && region < high)) { // the game's own: not the card's part
                    const u64 part_end = region < low && region_end > low ? low : region_end;
                    bytes += part_end - at;
                    constexpr u64 kPiece = 1ull << 20; // a page that goes away costs one piece at most
                    for (u64 piece = at; piece < part_end; piece += kPiece) {
                        const u64 piece_end = piece + kPiece + 24 < part_end ? piece + kPiece + 24 : part_end;
                        u64 from = piece;
                        while (from + 28 <= piece_end) {
                            u64 next = piece_end;
                            const u32 count = ScanForRecords(from, piece_end, low, high, found, kRoom, &next);
                            if (count != 0) {
                                AcquireSRWLockExclusive(&s.scan_lock);
                                for (u32 i = 0; i < count; ++i) {
                                    std::array<u32, 7> record;
                                    std::memcpy(record.data(), found[i], 28);
                                    if (handed.insert(record).second) {
                                        s.scan_found.push_back(record);
                                        ++records;
                                    }
                                }
                                ReleaseSRWLockExclusive(&s.scan_lock);
                            }
                            from = next;
                        }
                    }
                }
                at = region_end > at ? region_end : at + 0x1000;
            }
            s.scan_passes.fetch_add(1, std::memory_order_relaxed);
            if (records != 0) {
                LOG_INFO(kLog, "the scanner found %u new records of compute programs in the game's own memory (%zu "
                               "programs' code seen so far)", records, code_seen.size());
            }
        }
        QueryPerformanceCounter(&done);
        s.scan_bytes.fetch_add(bytes, std::memory_order_relaxed);
        s.scan_microseconds.fetch_add(
            static_cast<u64>((done.QuadPart - begin.QuadPart) * 1000000 / frequency.QuadPart),
            std::memory_order_relaxed);
    }
}

// The pages the game wrote (as SyncMemory found them, offsets into the memory) go to the scanner.
void QueueScan(State& s, const std::vector<VkBufferCopy>& regions) {
    if (!s.scan_started) {
        s.scan_started = true;
        const HANDLE thread = CreateThread(nullptr, 0, &ProgramScanner, nullptr, 0, nullptr);
        if (thread != nullptr) {
            SetThreadPriority(thread, THREAD_PRIORITY_BELOW_NORMAL);
            CloseHandle(thread);
        }
    }
    AcquireSRWLockExclusive(&s.scan_lock);
    for (const VkBufferCopy& region : regions) {
        s.scan_ranges.push_back({s.memory_base + region.dstOffset, s.memory_base + region.dstOffset + region.size});
    }
    ReleaseSRWLockExclusive(&s.scan_lock);
    WakeConditionVariable(&s.scan_wake);
}

// Once a frame, on the game's thread: the records the scanner found become programs for the
// helpers to make (ForeseeDispatch checks each: a program that reads textures, or one already
// made or listed, is left alone). At most about a millisecond a frame.
void TakeScanned(State& s, bool all = false) {
    if (!s.scan_started) {
        return;
    }
    LARGE_INTEGER frequency, start, now;
    QueryPerformanceFrequency(&frequency);
    QueryPerformanceCounter(&start);
    for (;;) {
        std::array<u32, 7> record;
        AcquireSRWLockExclusive(&s.scan_lock);
        const bool any = !s.scan_found.empty();
        if (any) {
            record = s.scan_found.back();
            s.scan_found.pop_back();
        }
        ReleaseSRWLockExclusive(&s.scan_lock);
        if (!any) {
            break;
        }
        s.scan_sh[Pm4::kShComputePgmLo] = record[0];
        s.scan_sh[Pm4::kShComputePgmLo + 1] = record[1];
        s.scan_sh[Pm4::kShComputeRsrc1] = record[2];
        s.scan_sh[Pm4::kShComputeRsrc1 + 1] = record[3];
        for (u32 k = 0; k < 3; ++k) {
            s.scan_sh[Pm4::kShComputeNumThreadX + k] = record[4 + k];
        }
        ++s.scan_records;
        ForeseeDispatch(s, s.scan_sh, false);
        QueryPerformanceCounter(&now);
        if (!all && (now.QuadPart - start.QuadPart) * 1000 > frequency.QuadPart) {
            break; // the rest next frame
        }
    }
    QueryPerformanceCounter(&now);
    s.scan_take_ms += static_cast<double>(now.QuadPart - start.QuadPart) * 1000.0 /
                      static_cast<double>(frequency.QuadPart);
}

// The game waits here, at the end of a frame, until every compute program of the cache (and any
// found in its memory, when its files could not be read) has its pipeline: with nothing kept by
// the driver yet (the first start, a new driver, a new version of this program) that is minutes
// of the processors' work, and without the wait every dispatch that came before its program was
// ready froze the picture on its own, effect after effect. With the driver's cache it is a
// blink. The cache's programs are waited for at the first frame, before the game shows anything;
// the window's title says how far it is.
void HoldForPrograms(State& s) {
    if (!Config::Get().gpu_scan_hold) {
        return;
    }
    const auto pending = [&s] {
        AcquireSRWLockExclusive(&s.scan_lock);
        const bool found = !s.scan_found.empty();
        ReleaseSRWLockExclusive(&s.scan_lock);
        return found || s.scan_done.load(std::memory_order_relaxed) < s.scan_queued;
    };
    if (!pending()) {
        return;
    }
    LARGE_INTEGER start;
    QueryPerformanceCounter(&start);
    const u32 done_before = s.scan_done.load(std::memory_order_relaxed);
    s.holding.store(true, std::memory_order_relaxed);
    WakeAllConditionVariable(&s.hold_wake);
    ULONGLONG last_title = 0;
    while (pending()) {
        TakeScanned(s, true);
        Prepared* job = nullptr; // this thread makes them too
        AcquireSRWLockExclusive(&s.jobs_lock);
        if (!s.prepare_jobs.empty()) {
            job = s.prepare_jobs.front();
            s.prepare_jobs.pop_front();
        }
        ReleaseSRWLockExclusive(&s.jobs_lock);
        u8 queued = Prepared::kQueued;
        if (job != nullptr) {
            if (job->state.compare_exchange_strong(queued, Prepared::kRunning, std::memory_order_acq_rel)) {
                RunPrepared(s, *job);
            }
        } else {
            Sleep(1);
        }
        const ULONGLONG now = GetTickCount64();
        const double so_far = MillisecondsSince(start);
        if (so_far > 300 && now - last_title >= 500) {
            last_title = now;
            wchar_t title[200];
            std::swprintf(title, std::size(title),
                          L"Second Son Native \u2014 preparing the effects: %u of %u (slow only the first time)",
                          s.scan_done.load(std::memory_order_relaxed), s.scan_queued);
            Host::Window::SetTitle(title);
        }
        if (so_far > 20.0 * 60.0 * 1000.0) {
            LOG_WARN(kLog, "gave up holding the game for its compute programs after 20 minutes (%u of %u made)",
                     s.scan_done.load(std::memory_order_relaxed), s.scan_queued);
            break;
        }
    }
    s.holding.store(false, std::memory_order_relaxed);
    const double ms = MillisecondsSince(start);
    s.hold_ms += ms;
    if (ms > 50) {
        ++s.holds;
        LOG_INFO(kLog, "frame %llu: the game was held for %.1f s while %u compute programs were made (%u of %u "
                       "ready now), so that no effect waits for its program later",
                 s.frame, ms / 1000.0, s.scan_done.load(std::memory_order_relaxed) - done_before,
                 s.scan_done.load(std::memory_order_relaxed), s.scan_queued);
    }
}

// A frame with many of its draws left out is not shown, and the game waits here until the helpers
// have made what those draws wait for. A draw whose program or pipeline is still being made is
// left out (the game does not wait at the draw, and the helpers make many at once); when a scene
// loads that is hundreds of draws at once, for about thirty frames even with everything in the
// driver's cache, and the scene showed up piece by piece while the game already ran. Now the
// picture on the screen stays as it was, the game stands still, all the processors make the
// missing programs and pipelines, and the next frame has them: a blink with the driver's cache,
// seconds the first time a scene is ever loaded (the window's title then says how far it is).
// A few draws left out in an otherwise whole frame (a new effect in the middle of play) change
// nothing here: the frame is shown and the game goes on. It starts with a frame that has an
// eighth or more of its draws (and at least 48) waiting for a program or a pipeline, and goes on
// until a frame has fewer than 16 waiting. Draws that wait for a texture's pixels do not count:
// that is not the helpers' work, and textures come and go all through play.
// True: this frame is not to be shown.
//
// Tunnel, warm (18/11/2026): the scene's first four frames had 4963, 3046, 1478 and 249 of about
// 5350 draws left out, and were shown; now none of the four is.
bool HoldForDraws(State& s) {
    const u32 asked = s.frame_draws + s.frame_waiting;
    const u32 waiting = s.frame_waiting_cause[0] + s.frame_waiting_cause[1] + s.frame_waiting_cause[3];
    using Decision = Timing::HiddenDrawRun::Decision;
    const bool hold = Config::Get().gpu_draw_hold;
    const Decision decision = s.hidden_draw_run.Update(hold, waiting, asked, hold ? Log::Microseconds() : 0);
    if (decision == Decision::Expired) {
        LOG_WARN(kLog, "frame %llu: %.0f s of frames with many draws left out (%u of %u in this one); "
                       "they are shown as they are from now on",
                 s.frame, Timing::kHiddenDrawUs / 1'000'000.0, waiting, asked);
    }
    if (decision != Decision::Hide) {
        return false;
    }
    ++s.frames_hidden;
    const auto pending = [&s] {
        return s.draw_jobs_done.load(std::memory_order_acquire) < s.draw_jobs_queued.load(std::memory_order_acquire);
    };
    if (!pending()) {
        return true; // what its draws wait for is not a helper's job (a texture's pixels): the next frame
    }
    LARGE_INTEGER start;
    QueryPerformanceCounter(&start);
    const u32 done_before = s.draw_jobs_done.load(std::memory_order_acquire);
    s.holding.store(true, std::memory_order_relaxed);
    WakeAllConditionVariable(&s.hold_wake);
    ULONGLONG last_title = 0;
    while (pending()) {
        AcquireSRWLockExclusive(&s.jobs_lock); // this thread makes them too
        if (!s.translate_jobs.empty() || !s.jobs.empty()) {
            RunDrawJob(s);
        } else {
            ReleaseSRWLockExclusive(&s.jobs_lock);
            Sleep(1);
        }
        const ULONGLONG now = GetTickCount64();
        const double so_far = MillisecondsSince(start);
        if (so_far > 300 && now - last_title >= 500) {
            last_title = now;
            wchar_t title[200];
            std::swprintf(title, std::size(title),
                          L"Second Son Native \u2014 preparing the scene's drawings: %u of %u (slow only the "
                          L"first time)",
                          s.draw_jobs_done.load(std::memory_order_relaxed) - done_before,
                          s.draw_jobs_queued.load(std::memory_order_relaxed) - done_before);
            Host::Window::SetTitle(title);
        }
        if (so_far > 5.0 * 60.0 * 1000.0) {
            LOG_WARN(kLog, "gave up holding the game for its draws' pipelines after 5 minutes");
            break;
        }
    }
    s.holding.store(false, std::memory_order_relaxed);
    const double ms = MillisecondsSince(start);
    s.draw_hold_ms += ms;
    ++s.draw_holds;
    if (ms > 50) {
        LOG_INFO(kLog, "frame %llu: %u of its %u draws were left out; the game was held for %.2f s while %u programs "
                       "and pipelines of draws were made, and the frame is not shown",
                 s.frame, waiting, asked, ms / 1000.0,
                 s.draw_jobs_done.load(std::memory_order_relaxed) - done_before);
    }
    return true;
}

// Walks a command buffer for its compute dispatches (ForeseeDispatch), with its own copy of the
// compute registers, starting from the stream's (`sh`), and into the buffers it calls.
void ForeseeBuffer(State& s, u32* sh, const u32* words, u32 count, u32 depth) {
    u32 i = 0;
    while (i < count) {
        const u32 header = words[i];
        const u32 type = Pm4::PacketType(header);
        if (type == 2) {
            ++i;
            continue;
        }
        if (type != 3) {
            i += 1 + (((header >> 16) & 0x3FFFu) + 1);
            continue;
        }
        const u32 body_words = Pm4::BodyWords(header);
        if (i + 1 + body_words > count) {
            return;
        }
        const u32* body = words + i + 1;
        const u32 op = Pm4::PacketOp(header);
        if (op == Pm4::kOpSetShReg && body_words >= 2) {
            const u32 first = body[0] & 0xFFFF;
            for (u32 k = 1; k < body_words && first + k - 1 < kSpaceSize; ++k) {
                sh[first + k - 1] = body[k];
            }
        } else if (op == Pm4::kOpDispatchDirect || op == Pm4::kOpDispatchIndirect) {
            ForeseeDispatch(s, sh);
        } else if (op == Pm4::kOpIndirectBuffer && body_words >= 3 && depth < 4) {
            const u64 address = (body[0] & ~3ull) | (static_cast<u64>(body[1] & 0xFFFF) << 32);
            const u32 nested = body[2] & 0xFFFFF;
            Kernel::Memory::Mapping mapping;
            if (Kernel::Memory::Find(address, &mapping) && !mapping.reserved_only &&
                address + 4ull * nested <= mapping.address + mapping.size) {
                ForeseeBuffer(s, sh, reinterpret_cast<const u32*>(address), nested, depth + 1);
            }
        }
        i += 1 + body_words;
    }
}

// compute_check (docs/compute-check.md). A program is compared with the interpreter when it writes
// memory through buffers whose places are known, reads no texture, does not run in lockstep
// (WantComputeCheck), and the interpreter has every instruction its group 0 runs (ProbeCompute).
// Each variant is tried at most kCheckTries times, until one comparison is done.
constexpr u8 kCheckTries = 4, kCheckDone = 0xFF;
constexpr u8 kProbeRan = 1, kProbeLacks = 2, kProbeLeftOut = 3; // State::check_probes
constexpr u32 kProbeSteps = 20000;                              // per thread of the probe

// The program's name for the check: its hash (as the log prints it), or the cached code's identity.
u64 CheckedProgram(const ComputeProgram& program) {
    return program.info.hash != 0 ? program.info.hash : reinterpret_cast<u64>(&program);
}

// The gate: whether this dispatch of the program (`variant`, Dispatch's key) is one to compare.
// Programs it leaves out are counted once, by reason.
bool WantComputeCheck(State& s, const ComputeProgram& program, const Gcn::ComputeSetup& setup, u64 variant) {
    if (s.check_buffer == VK_NULL_HANDLE) {
        return false;
    }
    const u64 only = Config::Get().compute_check_program;
    if (only != 0 && only != program.info.hash) {
        return false;
    }
    const u64 id = CheckedProgram(program);
    u8& probe = s.check_probes[id];
    if (probe == 0) {
        State::ComputeCheckTotals& c = s.compute_check;
        u32* const left = !program.info.writes_memory                 ? &c.left_no_writes
                          : program.info.resources.written_unknown ? &c.left_unknown_place
                          : !program.info.uses.empty()             ? &c.left_textures
                          : setup.lockstep                         ? &c.left_lockstep
                                                                   : nullptr;
        if (left != nullptr) {
            ++*left;
            probe = kProbeLeftOut;
        }
    }
    if (probe == kProbeLeftOut || probe == kProbeLacks) {
        return false;
    }
    const auto tries = s.check_tries.find(Mix(id, variant));
    return tries == s.check_tries.end() || (tries->second != kCheckDone && tries->second < kCheckTries);
}

// The probe, the first time a program passes the gate: its group 0 runs in the interpreter over
// the game's pages as they are now (the run only reads them), with no wait for the card. A program
// with an instruction the interpreter lacks is never compared, and the census counts the
// instruction; anything else that stops the run is left to the comparison, which reports it.
bool ProbeCompute(State& s, u64 address, const ComputeProgram& program, const Gcn::ComputeSetup& setup,
                  const u32* user_data) {
    u8& probe = s.check_probes[CheckedProgram(program)];
    if (probe != 0) {
        return probe == kProbeRan;
    }
    LARGE_INTEGER start;
    QueryPerformanceCounter(&start);
    Gcn::ComputeRun run;
    run.program = address;
    std::memcpy(run.user_data, user_data, sizeof(run.user_data));
    for (u32 k = 0; k < 3; ++k) {
        run.threads[k] = setup.threads[k];
    }
    run.group_number_axes = setup.group_number_axes;
    run.first_system_register = setup.first_system_register;
    run.step_limit = kProbeSteps;
    run.shared_words = setup.shared_words;
    Gcn::ComputeMemory memory;
    memory.low = s.memory_base;
    memory.high = s.memory_base + s.memory_size;
    const u32* store = reinterpret_cast<const u32*>(s.global_store);
    memory.global_store.assign(store, store + Gcn::kGlobalStoreWords); // as it is now: the probe only reads
    const u32 group[3] = {0, 0, 0};
    const u32 total = setup.threads[0] * setup.threads[1] * setup.threads[2];
    Gcn::RunReport stop; // of the first thread that did not end well
    u64 steps = 0;
    u32 ran = 0;
    while (ran < total && stop.status == Gcn::RunStatus::Ok) {
        const u32 thread[3] = {ran % setup.threads[0], (ran / setup.threads[0]) % setup.threads[1],
                               ran / (setup.threads[0] * setup.threads[1])};
        const Gcn::RunReport report = Gcn::RunComputeThread(run, group, thread, ran, memory);
        steps += report.steps;
        ++ran;
        if (report.status != Gcn::RunStatus::Ok) {
            stop = report;
        }
    }
    const double ms = MillisecondsSince(start);
    s.compute_check.probe_ms += ms;
    s.compute_check.ms += ms;
    if (stop.status == Gcn::RunStatus::UnknownInstruction) {
        probe = kProbeLacks;
        ++s.compute_check.unsupported;
        const u32 instruction_class = Gcn::InstructionClass(stop.word);
        auto& missing = s.check_missing[instruction_class];
        ++missing.first;
        missing.second = stop.word;
        char name[24];
        Gcn::InstructionClassName(instruction_class, name, sizeof(name));
        LOG_INFO(kLog, "compute check: program %#llx (%08X) not compared: the interpreter lacks instruction %08x "
                       "(%s) at +%#x",
                 address, program.info.hash, stop.word, name, stop.offset);
        return false;
    }
    probe = kProbeRan;
    ++s.compute_check.runnable;
    char notes[96] = "";
    if (stop.status != Gcn::RunStatus::Ok) {
        std::snprintf(notes, sizeof(notes), "; thread %u stopped: %s at +%#x", ran - 1, Gcn::StatusName(stop.status),
                      stop.offset);
    } else if (memory.cross_thread != 0) {
        std::snprintf(notes, sizeof(notes), "; its threads talk through memory (%u times)", memory.cross_thread);
    }
    LOG_INFO(kLog, "compute check: program %#llx (%08X) runs in the interpreter: group 0, %u of %u threads, "
                   "%llu steps, %zu pages read, %zu words written%s (%.1f ms)",
             address, program.info.hash, ran, total, static_cast<unsigned long long>(steps), memory.pages.size(),
             memory.written.size(), notes, ms);
    return true;
}

// The buffers a compute program writes (Gcn::ReadResources), as offsets [start, end) into the
// card's copy of the memory: what goes back to the game's pages when the batch ends (Flush).
std::vector<std::pair<u64, u64>> WrittenRanges(const State& s, const std::vector<std::array<u32, 4>>& written_buffers) {
    std::vector<std::pair<u64, u64>> ranges;
    for (const std::array<u32, 4>& w : written_buffers) {
        const u64 base = w[0] | (static_cast<u64>(w[1] & 0xFF) << 32);
        const u32 stride = (w[1] >> 16) & 0x3FFF;
        const u64 bytes = stride != 0 ? static_cast<u64>(stride) * w[2] : w[2];
        if (base < s.memory_base || base >= s.memory_base + s.memory_size || bytes == 0) {
            continue;
        }
        const u64 start = (base - s.memory_base) & ~3ull;
        u64 end = (base - s.memory_base + bytes + 3) & ~3ull;
        end = end > s.memory_size ? s.memory_size : end;
        ranges.push_back({start, end});
    }
    return ranges;
}

bool PreparePixelStores(State& s, const PixelVariant& pixel, Gcn::ShaderConstants& constants,
                        PixelStoreDraw& store) {
    const auto refuse = [](const char* reason) {
        static std::set<std::string_view> noted;
        if (noted.insert(reason).second) {
            LOG_WARN(kLog, "pixel_stores: bokeh extraction skipped: %s", reason);
        }
        return false;
    };
    if (pixel.targets != 0 || pixel.reads_textures || pixel.stored.size() != 1 ||
        s.pixel_resources == nullptr || s.pixel_resources->written_unknown) {
        return refuse("the shader's outputs are unsupported");
    }
    std::vector<std::array<u32, 4>> buffers;
    std::vector<Gcn::TextureWords> unused_textures; // ReadResources clears both lists: they must exist
    std::vector<Gcn::SamplerWords> unused_samplers;
    if (!Gcn::ReadResources(*s.pixel_resources, constants.pixel_user_data, &unused_textures, &unused_samplers, &buffers) ||
        buffers.size() != 1) {
        return refuse("the record buffer descriptor is unavailable");
    }
    const auto& buffer = buffers[0];
    const u64 base = buffer[0] | (static_cast<u64>(buffer[1] & 0xFF) << 32);
    const u64 bytes = 24ull * buffer[2];
    store.ranges = WrittenRanges(s, buffers);
    if (((buffer[1] >> 16) & 0x3FFF) != 24 || (base & 3) != 0 || (buffer[1] >> 31) != 0 ||
        (buffer[3] & (1u << 23)) != 0 || store.ranges.empty() || !Kernel::Memory::Readable(base, bytes) ||
        store.ranges[0].second - store.ranges[0].first != bytes) {
        return refuse("the record buffer is not a mapped range of 24-byte elements");
    }
    const u32 output = pixel.stored[0];
    if (output >= s.pixel_textures.size()) {
        return refuse("the image descriptor is unavailable");
    }
    Textures::Shape shape = Textures::ShapeOf(s.pixel_textures[output]);
    u32 aspect;
    Target* picture = FindTarget(s, shape, &aspect);
    if (picture == nullptr || aspect != kAspectColour || picture->layers != 1 || picture->levels != 1 ||
        shape.type != 9 || shape.base_layer != 0 || shape.first_level != 0 ||
        shape.format != VK_FORMAT_R16G16B16A16_SFLOAT || picture->format != shape.format ||
        OrderWrittenThrough(shape) != picture->swap) {
        return refuse("the output needs an existing single-level RGBA16F target with matching components");
    }
    store.picture = picture;
    for (u32 i = 0; i < s.pixel_textures.size(); ++i) {
        if (i == output && constants.texture_slot[i] == 0) {
            continue; // write-only descriptor
        }
        if (constants.texture_slot[i] == 0) {
            return refuse("a sampled input is unavailable");
        }
        Textures::Shape input = Textures::ShapeOf(s.pixel_textures[i]);
        u32 input_aspect;
        if (FindTarget(s, input, &input_aspect) != picture) {
            continue;
        }
        if (input.type != 9 || input.first_level != 0) {
            return refuse("an aliased sampled input needs another layer or mip");
        }
        if (picture->copy == nullptr) {
            auto copy = std::make_unique<Target>();
            copy->address = picture->address;
            copy->width = picture->width;
            copy->height = picture->height;
            copy->format = picture->format;
            copy->swap = picture->swap;
            if (!CreateTargetImage(s, copy.get())) {
                return false;
            }
            picture->copy = std::move(copy);
        }
        const u32 slot = TargetSlot(s, *picture->copy, input, input_aspect);
        if (slot == 0) {
            return refuse("the input snapshot has no texture slot");
        }
        constants.texture_slot[i] = static_cast<u16>(slot);
        store.reads_own_picture = true;
    }
    std::array<VkImageView, Gcn::kStorageSlots> written;
    written.fill(WrittenView(s, s.written_stand_in, 0));
    written[0] = WrittenView(s, *picture, 0);
    if (s.broken) {
        return false;
    }
    store.written_set = WrittenSet(s, written);
    if (store.written_set == VK_NULL_HANDLE) {
        return refuse("no storage image descriptor set is available");
    }
    if (s.frame == s.moment_frame || s.frame == Chosen(s, Config::Get().gpu_trace)) {
        LOG_INFO(kLog, "pixel_stores: frame %llu pass %u, GDS byte %#x, records %#llx (%u slots), picture %#llx%s",
                 s.frame, s.pass_number, constants.pixel_user_data[14] >> 16, base, buffer[2], picture->address,
                 store.reads_own_picture ? " (sampled from a snapshot)" : "");
    }
    return true;
}

// One comparison of a dispatch with the interpreter, from PrepareComputeCheck on.
struct ComputeCheck {
    u64 tries_key = 0;          // in State::check_tries
    Gcn::ComputeRun run;        // the program, its user data and its groups' shape
    bool wave_votes = false;    // ComputeSetup::wave_votes of the translation that ran
    std::vector<std::array<u32, 4>> written_buffers; // the descriptors it writes through
    Gcn::ComputeMemory memory;  // what the interpreter read and wrote
    u32 groups[3] = {};         // the dispatch's group counts
    bool indirect = false;      // read from memory, as the card reads them
    std::vector<u64> sampled;   // the groups the interpreter ran (linear numbers, x fastest), in order
    u32 threads_per_group = 0;
    u64 steps = 0;
    // As offsets [start, end) into the card's copy of the memory: the pages read (inputs), the
    // words written (outputs, gaps of 64 bytes or less filled), and what goes back to the game.
    std::vector<std::pair<u64, u64>> inputs, outputs, copied_back;
    u64 input_bytes = 0, output_bytes = 0;
    u64 outside_copy_back = 0;  // words written outside every copied_back range
    u64 first_outside = 0;      // the first of them
    bool whole = false;         // the outputs hold the whole buffers it writes: stray writes show
    double wait_ms = 0, interpreter_ms = 0;
};

constexpr u32 kCheckSteps = 200000;           // per thread
constexpr u64 kCheckBudget = 50000000;        // steps per check, looked at between groups
constexpr u64 kCheckWholeBytes = 8ull << 20;  // whole written buffers copied to find stray writes

// Before the dispatch is recorded: waits for the card (everything before the dispatch has run and
// what it wrote is back in the game's pages), runs the sampled groups (docs/compute-check.md,
// section 9) in the interpreter over a private copy of the pages, and lists what to copy from the
// card. False when there is nothing to compare; the reason is logged and the attempt counted.
bool PrepareComputeCheck(State& s, u64 address, const ComputeProgram& program, const Gcn::ComputeSetup& setup,
                         const u32* sh, const u32 direct_groups[3], u64 indirect_args, u64 variant,
                         const std::vector<std::array<u32, 4>>& written_buffers, ComputeCheck* check) {
    State::ComputeCheckTotals& totals = s.compute_check;
    const u64 id = CheckedProgram(program);
    check->tries_key = Mix(id, variant);
    ++s.check_tries[check->tries_key];
    const auto give_up = [&](bool inconclusive, const char* why) {
        totals.inconclusive += inconclusive ? 1 : 0;
        LOG_INFO(kLog, "compute check: program %#llx (%08X) not compared this time: %s", address, program.info.hash,
                 why);
        return false;
    };
    LARGE_INTEGER start;
    QueryPerformanceCounter(&start);
    Flush(s); // wait 1
    if (s.broken) {
        return false;
    }
    check->wait_ms = MillisecondsSince(start);
    QueryPerformanceCounter(&start);
    Gcn::ComputeMemory& memory = check->memory;
    memory.low = s.memory_base;
    memory.high = s.memory_base + s.memory_size;
    // The global store's counters (ds_append): after the wait, what the dispatch will start from.
    const u32* store = reinterpret_cast<const u32*>(s.global_store);
    memory.global_store.assign(store, store + Gcn::kGlobalStoreWords);
    check->indirect = indirect_args != 0;
    if (!check->indirect) {
        std::memcpy(check->groups, direct_groups, sizeof(check->groups));
    } else if (Gcn::ReadComputeMemory(memory, indirect_args, check->groups, sizeof(check->groups)) !=
               Gcn::RunStatus::Ok) {
        return give_up(true, "its group counts cannot be read");
    }
    const u64 groups = static_cast<u64>(check->groups[0]) * check->groups[1] * check->groups[2];
    if (groups == 0) {
        return give_up(false, "the dispatch runs no group");
    }
    // The groups to run: all of them when their threads fit under the cap; else group 0, the last
    // group (its threads meet the buffers' ends), then 1, 2, ... as far as the cap goes.
    check->threads_per_group = setup.threads[0] * setup.threads[1] * setup.threads[2];
    const u64 cap = std::max<u64>(1, Config::Get().compute_check_threads / check->threads_per_group);
    std::vector<u64> order;
    if (groups <= cap) {
        for (u64 g = 0; g < groups; ++g) {
            order.push_back(g);
        }
    } else {
        order.push_back(0);
        order.push_back(groups - 1);
        for (u64 g = 1; order.size() < cap && g < groups - 1; ++g) {
            order.push_back(g);
        }
    }
    Gcn::ComputeRun& run = check->run;
    run.program = address;
    std::memcpy(run.user_data, &sh[0x240], sizeof(run.user_data));
    for (u32 k = 0; k < 3; ++k) {
        run.threads[k] = setup.threads[k];
    }
    run.group_number_axes = setup.group_number_axes;
    run.first_system_register = setup.first_system_register;
    run.step_limit = kCheckSteps;
    run.shared_words = setup.shared_words;
    check->wave_votes = setup.wave_votes;
    check->written_buffers = written_buffers;
    for (size_t i = 0; i < order.size() && check->steps < kCheckBudget; ++i) {
        const u64 linear = order[i];
        const u32 group[3] = {static_cast<u32>(linear % check->groups[0]),
                              static_cast<u32>((linear / check->groups[0]) % check->groups[1]),
                              static_cast<u32>(linear / (static_cast<u64>(check->groups[0]) * check->groups[1]))};
        for (u32 t = 0; t < check->threads_per_group; ++t) {
            const u32 thread[3] = {t % setup.threads[0], (t / setup.threads[0]) % setup.threads[1],
                                   t / (setup.threads[0] * setup.threads[1])};
            const u32 writer = static_cast<u32>(i) * check->threads_per_group + t;
            const Gcn::RunReport report = Gcn::RunComputeThread(run, group, thread, writer, memory);
            check->steps += report.steps;
            if (report.status == Gcn::RunStatus::Ok) {
                continue;
            }
            check->interpreter_ms = MillisecondsSince(start);
            totals.ms += check->wait_ms + check->interpreter_ms;
            char why[160];
            std::snprintf(why, sizeof(why), "thread %u,%u,%u of group %u,%u,%u stopped: %s (instruction %08x at +%#x)",
                          thread[0], thread[1], thread[2], group[0], group[1], group[2],
                          Gcn::StatusName(report.status), report.word, report.offset);
            if (report.status == Gcn::RunStatus::UnknownInstruction) { // missed by the probe: never again
                s.check_probes[id] = kProbeLacks;
                ++totals.unsupported;
                auto& missing = s.check_missing[Gcn::InstructionClass(report.word)];
                ++missing.first;
                missing.second = report.word;
            }
            return give_up(report.status != Gcn::RunStatus::UnknownInstruction, why);
        }
        check->sampled.push_back(linear);
    }
    check->interpreter_ms = MillisecondsSince(start);
    totals.ms += check->wait_ms + check->interpreter_ms;
    if (memory.cross_thread != 0) {
        char why[128];
        std::snprintf(why, sizeof(why), "its threads talk through memory (%u times; the last at %#llx)",
                      memory.cross_thread, static_cast<unsigned long long>(memory.cross_address));
        return give_up(true, why);
    }
    if (memory.written.empty()) {
        char why[96];
        std::snprintf(why, sizeof(why), "the %zu groups run wrote nothing", check->sampled.size());
        return give_up(false, why);
    }
    // What to copy from the card: the pages read, and the words written.
    for (const auto& [page, words] : memory.pages) {
        const u64 from = std::max(page, s.memory_base) - s.memory_base;
        const u64 to = std::min(page + 4096, s.memory_base + s.memory_size) - s.memory_base;
        if (!check->inputs.empty() && check->inputs.back().second == from) {
            check->inputs.back().second = to;
        } else {
            check->inputs.push_back({from, to});
        }
        check->input_bytes += to - from;
    }
    for (const auto& [word, value] : memory.written) {
        const u64 at = word - s.memory_base;
        if (!check->outputs.empty() && at <= check->outputs.back().second + 64) {
            check->outputs.back().second = at + 4;
        } else {
            check->outputs.push_back({at, at + 4});
        }
    }
    for (const auto& [from, to] : check->outputs) {
        check->output_bytes += to - from;
    }
    check->copied_back = WrittenRanges(s, written_buffers);
    for (const auto& [word, value] : memory.written) {
        const u64 at = word - s.memory_base;
        bool inside = false;
        for (const auto& [from, to] : check->copied_back) {
            inside = inside || (at >= from && at + 4 <= to);
        }
        if (!inside && check->outside_copy_back++ == 0) {
            check->first_outside = word;
        }
    }
    // Every group ran: the whole buffers it writes are copied too (up to kCheckWholeBytes), so the
    // words the card changes and the interpreter does not write show (stray writes: a store the
    // translation sends to the wrong place).
    u64 whole_bytes = 0;
    for (const auto& [from, to] : check->copied_back) {
        whole_bytes += to - from;
    }
    if (check->sampled.size() == groups && !check->copied_back.empty() && whole_bytes <= kCheckWholeBytes) {
        std::vector<std::pair<u64, u64>> all = check->outputs;
        all.insert(all.end(), check->copied_back.begin(), check->copied_back.end());
        std::sort(all.begin(), all.end());
        check->outputs.clear();
        for (const auto& [from, to] : all) {
            if (!check->outputs.empty() && from <= check->outputs.back().second + 64) {
                check->outputs.back().second = std::max(check->outputs.back().second, to);
            } else {
                check->outputs.push_back({from, to});
            }
        }
        check->output_bytes = 0;
        for (const auto& [from, to] : check->outputs) {
            check->output_bytes += to - from;
        }
        check->whole = true;
    }
    // Registers the GPU hands a thread that neither the translator nor the interpreter provides.
    const u32 rsrc2 = sh[Pm4::kShComputeRsrc1 + 1];
    const char* missing_registers = (rsrc2 & (1u << 10)) != 0 && (rsrc2 & 1) != 0
                                        ? "; it asks for the group's size and scratch registers, which neither side gives"
                                    : (rsrc2 & (1u << 10)) != 0 ? "; it asks for the group's size register, which neither side gives"
                                    : (rsrc2 & 1) != 0 ? "; it asks for the scratch registers, which neither side gives"
                                                       : "";
    LOG_INFO(kLog, "compute check: program %#llx (%08X) prepared: %s groups %ux%ux%u of %ux%ux%u threads; ran %zu "
                   "of %llu groups (%llu threads, %llu steps); read %zu pages (%llu KiB to copy in %zu pieces), "
                   "wrote %zu words (%llu KiB to copy in %zu pieces), %llu of them outside what goes back to the "
                   "game; waited %.1f ms, interpreter %.1f ms%s",
             address, program.info.hash, check->indirect ? "indirect," : "direct,", check->groups[0], check->groups[1],
             check->groups[2], setup.threads[0], setup.threads[1], setup.threads[2], check->sampled.size(),
             static_cast<unsigned long long>(groups),
             static_cast<unsigned long long>(check->sampled.size()) * check->threads_per_group,
             static_cast<unsigned long long>(check->steps), memory.pages.size(),
             static_cast<unsigned long long>(check->input_bytes >> 10), check->inputs.size(), memory.written.size(),
             static_cast<unsigned long long>(check->output_bytes >> 10), check->outputs.size(),
             static_cast<unsigned long long>(check->outside_copy_back), check->wait_ms, check->interpreter_ms,
             missing_registers);
    if (check->input_bytes > kCheckInputBytes || check->input_bytes + 2 * check->output_bytes > kComputeCheckBytes) {
        return give_up(true, "its copies would not fit in the check's buffer");
    }
    return true;
}

// A memory barrier in the batch being recorded, for the check's copies.
void CheckBarrier(State& s, VkPipelineStageFlags from, VkAccessFlags written, VkPipelineStageFlags to,
                  VkAccessFlags used) {
    VkMemoryBarrier barrier{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    barrier.srcAccessMask = written;
    barrier.dstAccessMask = used;
    Vk::vkCmdPipelineBarrier(Direct(s), from, to, 0, 1, &barrier, 0, nullptr, 0, nullptr);
}

// In the dispatch's batch, right before it: what the card's copy of the memory holds of the pages
// the interpreter read (the inputs, from offset 0 of the check's buffer) and of the words it wrote
// ("before", after the inputs). The first barrier also covers the copies that bring the card's
// copy up to date, submitted in front of the batch.
void RecordCheckInputs(State& s, const ComputeCheck& check) {
    CheckBarrier(s, VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                 VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_SHADER_WRITE_BIT,
                 VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                 VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT);
    std::vector<VkBufferCopy> regions;
    u64 at = 0;
    for (const auto* list : {&check.inputs, &check.outputs}) {
        for (const auto& [from, to] : *list) {
            regions.push_back(VkBufferCopy{from, at, to - from});
            at += to - from;
        }
    }
    Vk::vkCmdCopyBuffer(Direct(s), s.memory, s.check_buffer, static_cast<u32>(regions.size()), regions.data());
    // The dispatch writes what was just read: it waits for the copies.
    CheckBarrier(s, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0);
}

// After the dispatch: what the card wrote at the words the interpreter wrote ("after", behind
// "before"), and all the copies on their way to the processor once the batch is done.
void RecordCheckOutputs(State& s, const ComputeCheck& check) {
    // Also the global store, which the processor reads in place after the wait.
    CheckBarrier(s, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT,
                 VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_HOST_BIT,
                 VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_HOST_READ_BIT);
    std::vector<VkBufferCopy> regions;
    u64 at = check.input_bytes + check.output_bytes;
    for (const auto& [from, to] : check.outputs) {
        regions.push_back(VkBufferCopy{from, at, to - from});
        at += to - from;
    }
    Vk::vkCmdCopyBuffer(Direct(s), s.memory, s.check_buffer, static_cast<u32>(regions.size()), regions.data());
    CheckBarrier(s, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_HOST_BIT,
                 VK_ACCESS_HOST_READ_BIT);
}

// One word of a comparison, for the report and the dump.
struct CheckWord {
    u64 address;
    u32 interpreter, card, before;
    Gcn::Rounding rounding;
    u32 writer, offset;
};

// Where a word lies among the buffers the program writes: buffer, element, word in the element
// (buffer -1: in none of them).
struct BufferPlace {
    int buffer = -1;
    u64 element = 0;
    u32 word = 0;
};

BufferPlace PlaceOf(const ComputeCheck& check, u64 address) {
    BufferPlace place;
    for (size_t i = 0; i < check.written_buffers.size(); ++i) {
        const std::array<u32, 4>& w = check.written_buffers[i];
        const u64 base = w[0] | (static_cast<u64>(w[1] & 0xFF) << 32);
        const u32 stride = (w[1] >> 16) & 0x3FFF;
        const u64 bytes = stride != 0 ? static_cast<u64>(stride) * w[2] : w[2];
        if (address >= base && address < base + bytes) {
            place.buffer = static_cast<int>(i);
            place.element = stride != 0 ? (address - base) / stride : 0;
            place.word = static_cast<u32>((stride != 0 ? (address - base) % stride : address - base) / 4);
            break;
        }
    }
    return place;
}

// The group and the thread in it of a writer number (PrepareComputeCheck: the n-th group run times
// the threads per group, plus the thread's number in the group); false for a word several threads'
// atomics changed.
bool ThreadOf(const ComputeCheck& check, u32 writer, u32 group[3], u32 thread[3]) {
    if (writer == Gcn::ComputeMemory::kManyWriters || writer / check.threads_per_group >= check.sampled.size()) {
        group[0] = group[1] = group[2] = thread[0] = thread[1] = thread[2] = 0;
        return false;
    }
    const u64 linear = check.sampled[writer / check.threads_per_group];
    const u32 t = writer % check.threads_per_group;
    group[0] = static_cast<u32>(linear % check.groups[0]);
    group[1] = static_cast<u32>((linear / check.groups[0]) % check.groups[1]);
    group[2] = static_cast<u32>(linear / (static_cast<u64>(check.groups[0]) * check.groups[1]));
    thread[0] = t % check.run.threads[0];
    thread[1] = (t / check.run.threads[0]) % check.run.threads[1];
    thread[2] = t / (check.run.threads[0] * check.run.threads[1]);
    return true;
}

// "thread 3,0,0 of group 1,0,0", or the atomics of several threads.
void WhoWrote(const ComputeCheck& check, u32 writer, char* out, size_t size) {
    u32 group[3], thread[3];
    if (ThreadOf(check, writer, group, thread)) {
        std::snprintf(out, size, "thread %u,%u,%u of group %u,%u,%u", thread[0], thread[1], thread[2], group[0],
                      group[1], group[2]);
    } else {
        std::snprintf(out, size, "several threads (atomics, or parts of the word)");
    }
}

const char* RoundingName(Gcn::Rounding rounding) {
    switch (rounding) {
    case Gcn::Rounding::Float: return "float";
    case Gcn::Rounding::Rounded: return "rounded";
    case Gcn::Rounding::Ordered: return "placed by the threads' order";
    default: return "exact";
    }
}

// local\captures\compute-check\cs_<address>_<hash>.txt, next to the program's code (cs_<address>.bin,
// as tools\gcndis.py reads it): what the check ran and every word that differed.
void DumpComputeCheck(const State& s, u64 address, const ComputeProgram& program, const ComputeCheck& check,
                      const std::vector<CheckWord>& inputs, const std::vector<CheckWord>& outputs) {
    std::error_code ignored;
    std::filesystem::create_directories(Config::Get().root_dir + L"\\local\\captures\\compute-check", ignored);
    DumpCode("compute-check", "cs", address, "", true);
    wchar_t name[128];
    std::swprintf(name, std::size(name), L"\\local\\captures\\compute-check\\cs_%llx_%08X.txt", address,
                  program.info.hash);
    FILE* file = _wfopen((Config::Get().root_dir + name).c_str(), L"w");
    if (file == nullptr) {
        return;
    }
    const Gcn::ComputeRun& run = check.run;
    std::fprintf(file, "program %#llx (%08X)\n%s groups %ux%ux%u, threads per group %ux%ux%u, group number axes %u, "
                       "first system register %u, wave votes %s\nuser data:",
                 address, program.info.hash, check.indirect ? "indirect" : "direct", check.groups[0], check.groups[1],
                 check.groups[2], run.threads[0], run.threads[1], run.threads[2], run.group_number_axes,
                 run.first_system_register, check.wave_votes ? "on" : "off");
    for (const u32 word : run.user_data) {
        std::fprintf(file, " %08x", word);
    }
    std::fprintf(file, "\ngroups run (%zu, linear numbers, x fastest):", check.sampled.size());
    for (size_t i = 0; i < check.sampled.size() && i < 64; ++i) {
        std::fprintf(file, " %llu", static_cast<unsigned long long>(check.sampled[i]));
    }
    std::fprintf(file, "%s\n\n", check.sampled.size() > 64 ? " ..." : "");
    u32 lines = 0;
    if (!inputs.empty()) {
        std::fprintf(file, "words read that differ (address: game's pages, card's copy):\n");
        for (const CheckWord& w : inputs) {
            if (++lines > 10000) {
                break;
            }
            std::fprintf(file, "%#llx: %08x %08x\n", static_cast<unsigned long long>(w.address), w.interpreter, w.card);
        }
    }
    if (!outputs.empty()) {
        std::fprintf(file, "words written that differ (address buffer/element/word: interpreter card before "
                           "rounding; group; thread; store at):\n");
        for (const CheckWord& w : outputs) {
            if (++lines > 10000) {
                break;
            }
            const BufferPlace place = PlaceOf(check, w.address);
            char who[64];
            WhoWrote(check, w.writer, who, sizeof(who));
            std::fprintf(file, "%#llx %d/%llu/%u: %08x %08x %08x %s; %s; +%#x\n",
                         static_cast<unsigned long long>(w.address), place.buffer,
                         static_cast<unsigned long long>(place.element), place.word, w.interpreter, w.card, w.before,
                         RoundingName(w.rounding), who, w.offset);
        }
    }
    std::fclose(file);
}

// After the second wait. First the inputs: every word the interpreter read must be what the card's
// copy held right before the dispatch, or the card ran on other data and the comparison would prove
// nothing (that is itself a finding about how the card's copy is kept up to date). Then every word
// the interpreter wrote against the card's (docs/compute-check.md, section 8), and whether what the
// card wrote reached the game's pages.
void FinishComputeCheck(State& s, u64 address, const ComputeProgram& program, ComputeCheck& check) {
    LARGE_INTEGER start;
    QueryPerformanceCounter(&start);
    State::ComputeCheckTotals& totals = s.compute_check;
    std::vector<CheckWord> input_differences, output_differences;
    u64 at = 0; // where each page's bytes start in the check's buffer
    size_t read = 0;
    for (const auto& [page_address, page] : check.memory.pages) {
        const u64 from = std::max(page_address, s.memory_base) - s.memory_base;
        const u64 to = std::min(page_address + 4096, s.memory_base + s.memory_size) - s.memory_base;
        for (u32 index = 0; index < 1024; ++index) {
            const u64 word = page_address + 4ull * index - s.memory_base;
            if (((page->read[index / 64] >> (index % 64)) & 1) == 0 || word < from || word + 4 > to) {
                continue;
            }
            ++read;
            u32 card = 0;
            std::memcpy(&card, s.check_data + at + (word - from), 4);
            if (card != page->words[index]) {
                input_differences.push_back(
                    {page_address + 4ull * index, page->words[index], card, 0, Gcn::Rounding::Exact, 0, 0});
            }
        }
        at += to - from;
    }
    if (!input_differences.empty()) {
        totals.ms += MillisecondsSince(start);
        ++totals.inputs_differed;
        const CheckWord& first = input_differences.front();
        LOG_WARN(kLog, "compute check: program %#llx (%08X) not compared: %zu of the %zu words it read differ between "
                       "the game's pages and the card's copy (first at %#llx: pages %08x, card %08x)",
                 address, program.info.hash, input_differences.size(), read,
                 static_cast<unsigned long long>(first.address), first.interpreter, first.card);
        DumpComputeCheck(s, address, program, check, input_differences, {});
        return; // tried again, up to kCheckTries times
    }

    const u8* before = s.check_data + check.input_bytes;
    const u8* after = before + check.output_bytes;
    const u64 groups = static_cast<u64>(check.groups[0]) * check.groups[1] * check.groups[2];
    // An atomic's final value and a store placed by the threads' order depend on every thread of
    // the dispatch: they are compared only when the interpreter ran all groups.
    const bool all_groups = check.sampled.size() == groups;
    size_t range = 0;
    u64 range_at = 0; // where the current output range starts in "before" and "after"
    u32 not_written = 0, rounding_differences = 0, depend_on_rounding = 0, lost = 0;
    u32 ordered_words = 0, atomic_words = 0, left_out = 0;
    u64 first_lost = 0;
    double worst = 0;
    // The rules of docs/compute-check.md, section 8, for one word: true when it agrees.
    const auto agrees = [&](u32 e, u32 c, Gcn::Rounding rounding) {
        if (e == c) {
            return true;
        }
        if (rounding != Gcn::Rounding::Float) {
            return false;
        }
        const float fe = std::bit_cast<float>(e), fc = std::bit_cast<float>(c);
        if (std::isinf(fe) || std::isinf(fc)) {
            return fe == fc; // a tolerance relative to infinity would let any value pass
        }
        const double difference = std::fabs(static_cast<double>(fe) - static_cast<double>(fc));
        const double scale = std::max(1.0, std::fabs(static_cast<double>(fe)));
        const bool agree = (std::isnan(fe) && std::isnan(fc)) || difference <= 1e-3 * scale;
        if (agree) {
            worst = std::max(worst, difference / scale);
        }
        return agree;
    };
    // Stores placed by the threads' order, by store instruction and word in it: the interpreter's
    // values and the card's at the same places, compared as sets (sorted, then pair by pair).
    struct Seen {
        u32 value, before;
        u64 address;
        u32 writer;
        Gcn::Rounding rounding; // the value's own
    };
    struct SetOf {
        std::vector<Seen> mine, card;
        bool by_rounding = false; // which threads write depends on rounding: differences are classed so
    };
    std::map<std::pair<u32, u8>, SetOf> sets;
    u32 huge = 0; // words the card wrote that, read as floats, are beyond any sensible size
    for (const auto& [word_address, word] : check.memory.written) {
        const u64 offset = word_address - s.memory_base;
        while (offset >= check.outputs[range].second) {
            range_at += check.outputs[range].second - check.outputs[range].first;
            ++range;
        }
        const u64 position = range_at + (offset - check.outputs[range].first);
        u32 b = 0, c = 0;
        std::memcpy(&b, before + position, 4);
        std::memcpy(&c, after + position, 4);
        const u32 e = word.value;
        // A huge float in what a program wrote (the card and the interpreter may agree on it: a
        // mistake both share, or one in the inputs): the first one of a program, and how many.
        const float card_float = std::bit_cast<float>(c);
        if (c != b && std::isfinite(card_float) && std::fabs(card_float) > 1e15f && huge++ == 0) {
            LOG_WARN(kLog, "compute check: program %#llx (%08X) wrote %g (%08x) at %#llx; the interpreter has %g "
                           "(%08x) there, it was %08x before",
                     address, program.info.hash, card_float, c, static_cast<unsigned long long>(word_address),
                     std::bit_cast<float>(e), e, b);
        }
        // What the card wrote must be in the game's pages now (the copy back after the batch).
        Kernel::Memory::Mapping mapping;
        if (c != b && Kernel::Memory::Find(word_address, &mapping) && !mapping.reserved_only &&
            word_address + 4 <= mapping.address + mapping.size) {
            u32 page = 0;
            std::memcpy(&page, reinterpret_cast<const void*>(word_address), 4);
            if (page != c && lost++ == 0) {
                first_lost = word_address;
            }
        }
        const bool atomic = word.atomic != 0, ordered = word.rounding == Gcn::Rounding::Ordered;
        atomic_words += atomic ? 1 : 0;
        if ((atomic || ordered) &&
            (!all_groups || (atomic && ordered) || word.decided_by_order ||
             word.value_rounding == Gcn::Rounding::Ordered || check.memory.cut_by_order.count(word.offset) != 0)) {
            // No one answer to compare with: a swap's word, an atomic fed by the threads' order, a
            // store only some threads make, chosen by their order (a place under a limit), or a
            // value made from the order itself (from the place a thread was handed: which value
            // goes with which thread's data is the order's choice, so not even the set is fixed).
            ++left_out;
            continue;
        }
        if (ordered) {
            ++ordered_words;
            SetOf& set = sets[{word.offset, word.part}];
            set.mine.push_back({e, b, word_address, word.writer, word.value_rounding});
            set.card.push_back({c, b, word_address, word.writer, word.value_rounding});
            set.by_rounding = set.by_rounding || word.decided_by_rounding;
            continue;
        }
        depend_on_rounding += word.rounding != Gcn::Rounding::Exact ? 1 : 0;
        if (!agrees(e, c, word.rounding)) {
            not_written += c == b ? 1 : 0;
            rounding_differences += word.rounding != Gcn::Rounding::Exact ? 1 : 0;
            output_differences.push_back({word_address, e, c, b, word.rounding, word.writer, word.offset});
        }
    }
    if (huge > 1) {
        LOG_WARN(kLog, "compute check: program %#llx (%08X) wrote %u such huge floats in all", address, program.info.hash,
                 huge);
    }
    for (auto& [store, set] : sets) {
        std::vector<Seen>& mine = set.mine;
        std::vector<Seen>& card = set.card;
        // A set of floats by their value (rounding near zero must not move a value to the other end
        // of the order, as sorting the bits would) and with the float rule; any other set, mixed
        // ones too, by its bits and exactly (both sides must be ordered by the same key).
        const bool all_float = std::all_of(mine.begin(), mine.end(),
                                           [](const Seen& x) { return x.rounding == Gcn::Rounding::Float; });
        const auto key = [all_float](const Seen& x) {
            if (all_float) {
                const float f = std::bit_cast<float>(x.value);
                return std::pair<int, double>{std::isnan(f) ? 2 : 0, std::isnan(f) ? 0.0 : static_cast<double>(f)};
            }
            return std::pair<int, double>{1, static_cast<double>(x.value)};
        };
        const auto by_value = [&](const Seen& x, const Seen& y) { return key(x) < key(y); };
        std::sort(mine.begin(), mine.end(), by_value);
        std::sort(card.begin(), card.end(), by_value);
        for (size_t i = 0; i < mine.size(); ++i) {
            if (!agrees(mine[i].value, card[i].value, all_float ? Gcn::Rounding::Float : Gcn::Rounding::Exact)) {
                not_written += card[i].value == card[i].before ? 1 : 0;
                rounding_differences += set.by_rounding || mine[i].rounding != Gcn::Rounding::Exact ? 1 : 0;
                output_differences.push_back({mine[i].address, mine[i].value, card[i].value, card[i].before,
                                              Gcn::Rounding::Ordered, mine[i].writer, store.first});
            }
        }
    }
    // The global store's counters the run counted in or out (ds_append, ds_consume): their final
    // values, when every group ran. A counter some threads counted under a mask or a branch that
    // is not exact may differ by rounding.
    u32 counters = 0, counter_differences = 0, counter_rounding = 0;
    for (const u32 index : check.memory.global_used) {
        if (!all_groups) {
            ++left_out;
            continue;
        }
        ++counters;
        u32 card = 0;
        std::memcpy(&card, s.global_store + 4ull * index, 4);
        if (card != check.memory.global_store[index]) {
            const bool by_rounding = check.memory.global_by_rounding.count(index) != 0;
            counter_rounding += by_rounding ? 1 : 0;
            if (counter_differences++ < 4) {
                LOG_WARN(kLog, "compute check: program %#llx (%08X): the global store's word %u counts %u on the card "
                               "and %u in the interpreter%s",
                         address, program.info.hash, index, card, check.memory.global_store[index],
                         by_rounding ? " (counted under a condition that depends on rounding)" : "");
            }
        }
    }
    // Stray writes: words of the whole written buffers the card changed and the interpreter did not
    // write. When which threads write depends on rounding or on the order, the card may write other
    // places of its own: those are classed as rounding.
    u32 strays = 0, stray_before = 0, stray_card = 0;
    u64 first_stray = 0;
    bool strays_by_rounding = false;
    if (check.whole) {
        for (const auto& [word_address, word] : check.memory.written) {
            strays_by_rounding = strays_by_rounding || word.decided_by_rounding || word.decided_by_order;
        }
        auto next = check.memory.written.begin();
        u64 at = 0; // the word's place in "before" and "after"
        for (const auto& [from, to] : check.outputs) {
            for (u64 offset = from; offset < to; offset += 4, at += 4) {
                const u64 word_address = s.memory_base + offset;
                while (next != check.memory.written.end() && next->first < word_address) {
                    ++next;
                }
                if (next != check.memory.written.end() && next->first == word_address) {
                    continue; // the interpreter wrote it: compared above
                }
                u32 b = 0, c = 0;
                std::memcpy(&b, before + at, 4);
                std::memcpy(&c, after + at, 4);
                if (b != c && strays++ == 0) {
                    first_stray = word_address;
                    stray_before = b;
                    stray_card = c;
                }
            }
        }
        if (strays != 0) {
            LOG_WARN(kLog, "compute check: program %#llx (%08X) changed %u words the interpreter did not write (first at "
                           "%#llx: before %08x, card %08x)%s",
                     address, program.info.hash, strays, static_cast<unsigned long long>(first_stray), stray_before,
                     stray_card, strays_by_rounding ? "; which threads write depends on rounding or on the order" : "");
        }
    }
    const double ms = MillisecondsSince(start);
    totals.ms += ms;
    if (left_out == check.memory.written.size() && counters == 0 && strays == 0 && output_differences.empty()) {
        // Every word it wrote depends on the threads' order or on groups not run: nothing was
        // compared, which is no agreement. Trying again would leave out the same words.
        ++totals.inconclusive;
        s.check_tries[check.tries_key] = kCheckDone;
        LOG_INFO(kLog, "compute check: program %#llx (%08X) not compared: all %zu words it wrote depend on the "
                       "threads' order or on groups not run",
                 address, program.info.hash, check.memory.written.size());
        return;
    }
    ++totals.checked;
    totals.threads += static_cast<u64>(check.sampled.size()) * check.threads_per_group;
    totals.words += check.memory.written.size();
    totals.worst = std::max(totals.worst, worst);
    totals.copy_back_lost += lost != 0 ? 1 : 0;
    totals.outside_copy_back += check.outside_copy_back != 0 ? 1 : 0;
    s.check_tries[check.tries_key] = kCheckDone;
    const double check_ms = check.wait_ms + check.interpreter_ms + ms;
    if (output_differences.empty() && counter_differences == 0 && strays == 0) {
        ++totals.agreed;
        char kinds[240] = "";
        if (ordered_words != 0 || atomic_words != 0 || left_out != 0 || counters != 0) {
            std::snprintf(kinds, sizeof(kinds), "; %u placed by the threads' order, compared as sets; %u changed by "
                                                "atomics; %u counters of the global store; %u left out",
                          ordered_words, atomic_words, counters, left_out);
        }
        if (check.whole) {
            std::snprintf(kinds + std::strlen(kinds), sizeof(kinds) - std::strlen(kinds),
                          "; whole buffers: no stray write");
        }
        LOG_INFO(kLog, "compute check: program %#llx (%08X) agrees with the interpreter: %zu of %llu groups, %llu "
                       "threads, %zu words written (%u depend on rounding, largest difference %.2g%s), %zu words read, "
                       "%.0f ms",
                 address, program.info.hash, check.sampled.size(), static_cast<unsigned long long>(groups),
                 static_cast<unsigned long long>(check.sampled.size()) * check.threads_per_group,
                 check.memory.written.size(), depend_on_rounding, worst, kinds, read, check_ms);
    } else {
        ++totals.differed;
        totals.differed_rounding += rounding_differences == output_differences.size() &&
                                            counter_rounding == counter_differences &&
                                            (strays == 0 || strays_by_rounding)
                                        ? 1
                                        : 0;
        if (output_differences.empty() && counter_differences != 0) {
            LOG_WARN(kLog, "compute check: program %#llx (%08X) differs from the interpreter in %u of %u counters of "
                           "the global store (%u counted under a condition that depends on rounding)",
                     address, program.info.hash, counter_differences, counters, counter_rounding);
        }
        for (size_t i = 0; i < output_differences.size() && i < 9; ++i) {
            const CheckWord& w = output_differences[i];
            const BufferPlace place = PlaceOf(check, w.address);
            char who[64], where[320];
            WhoWrote(check, w.writer, who, sizeof(who));
            std::snprintf(where, sizeof(where), "%#llx (buffer %d, element %llu, word %u): interpreter %08x (%g), card "
                                                "%08x (%g), before %08x, %s; %s, store at +%#x",
                          static_cast<unsigned long long>(w.address), place.buffer,
                          static_cast<unsigned long long>(place.element), place.word, w.interpreter,
                          std::bit_cast<float>(w.interpreter), w.card, std::bit_cast<float>(w.card), w.before,
                          RoundingName(w.rounding), who, w.offset);
            if (i == 0) {
                LOG_WARN(kLog, "compute check: program %#llx (%08X) differs from the interpreter in %zu of %zu words "
                               "written (%u not written by the card, %u depend on rounding); first at %s%s",
                         address, program.info.hash, output_differences.size(), check.memory.written.size(),
                         not_written, rounding_differences, where,
                         check.wave_votes ? "; subgroup votes on: retry with --gpu_wave_votes=0 to tell the one-lane "
                                            "model from a translation error"
                                          : "");
            } else {
                LOG_WARN(kLog, "compute check:   also at %s", where);
            }
        }
        if (!output_differences.empty()) {
            DumpComputeCheck(s, address, program, check, {}, output_differences);
            LOG_WARN(kLog, "compute check: details in local\\captures\\compute-check\\cs_%llx_%08X.txt (the code: "
                           "cs_%llx.bin)",
                     address, program.info.hash, address);
        }
    }
    if (lost != 0) {
        LOG_WARN(kLog, "compute check: program %#llx (%08X): %u words the card wrote are not in the game's pages after "
                       "the copy back (first at %#llx)",
                 address, program.info.hash, lost, static_cast<unsigned long long>(first_lost));
    }
    if (check.outside_copy_back != 0) {
        LOG_WARN(kLog, "compute check: program %#llx (%08X) writes %llu words outside the buffers copied back to the "
                       "game (first at %#llx)",
                 address, program.info.hash, static_cast<unsigned long long>(check.outside_copy_back),
                 static_cast<unsigned long long>(check.first_outside));
    }
}

// The census of what kept programs from being compared, most programs first.
std::string MissingInstructions(const State& s) {
    std::vector<std::pair<u32, u32>> list; // programs, instruction class
    for (const auto& [instruction_class, entry] : s.check_missing) {
        list.push_back({entry.first, instruction_class});
    }
    std::sort(list.rbegin(), list.rend());
    std::string text;
    constexpr size_t kShown = 16;
    for (size_t i = 0; i < list.size() && i < kShown; ++i) {
        char name[24], item[48];
        Gcn::InstructionClassName(list[i].second, name, sizeof(name));
        std::snprintf(item, sizeof(item), "%s%s x%u", i == 0 ? "" : ", ", name, list[i].first);
        text += item;
    }
    if (list.size() > kShown) {
        text += ", and " + std::to_string(list.size() - kShown) + " more";
    }
    return text.empty() ? "none" : text;
}

// A dispatch: the compute program the shader registers `sh` name runs over the given number of
// groups. The graphics stream and each compute queue have registers of their own.
// A dispatch of the compute program the registers `sh` name, over the groups given, or, with
// `indirect_args`, over the groups the card reads from the game's memory there (three words, the
// layout of VkDispatchIndirectCommand), in its copy: whatever a program wrote there just before.
void Dispatch(State& s, const u32* sh, u32 groups_x, u32 groups_y, u32 groups_z, u64 indirect_args = 0) {
    if (s.broken || !Config::Get().gpu_compute) {
        return;
    }
    EndCopyRun(s);
    const u64 address = (static_cast<u64>(sh[Pm4::kShComputePgmLo]) << 8) |
                        (static_cast<u64>(sh[Pm4::kShComputePgmLo + 1] & 0xFF) << 40);
    const bool tracing = s.frame == Chosen(s, Config::Get().gpu_trace);
    const auto leave = [&](const char* why) {
        ++s.frame_dispatches_left;
        ++s.health_dispatches_left;
        if (s.frame == s.moment_frame) {
            char text[256];
            std::snprintf(text, sizeof(text), "a dispatch of compute program %#llx was left out: %s", address, why);
            MomentNote(s, text, true);
        }
        if (tracing) {
            LOG_INFO(kLog, "trace     dispatch of %#llx over %ux%ux%u groups left out: %s", address, groups_x,
                     groups_y, groups_z, why);
        }
    };
    const bool indirect = indirect_args != 0;
    if (address == 0 || (!indirect && (groups_x == 0 || groups_y == 0 || groups_z == 0)) || !EnsureMemory(s)) {
        leave("nothing to run");
        return;
    }
    if (indirect && ((indirect_args & 3) != 0 || indirect_args < s.memory_base ||
                     indirect_args + 12 > s.memory_base + s.memory_size)) {
        leave("its group counts are outside the memory the card sees");
        return;
    }
    ComputeProgram& program = AnalyzedCompute(s, address);
    if (!program.info.ok) {
        leave("not translated");
        return;
    }
    const u32* user_data = &sh[0x240];
    std::vector<Gcn::TextureWords> textures;
    std::vector<Gcn::SamplerWords> samplers;
    std::vector<std::array<u32, 4>> written_buffers;
    static const bool slot_report = Config::Get().moment_texture_slots;
    static const bool trace_textures = Config::Get().texture_timeline;
    if (!Gcn::ReadResources(program.info.resources, user_data, &textures, &samplers, &written_buffers,
                            (trace_textures || slot_report) ? &s.compute_descriptors : nullptr)) {
        leave("a descriptor pointer leads nowhere");
        return;
    }
    for (const std::array<u32, 4>& w : written_buffers) {
        // A buffer whose elements the GPU places per thread (ADD_TID_ENABLE, word 3 bit 23; or
        // interleaved by thread, SWIZZLE_ENABLE, word 1 bit 31): how scratch memory is laid out.
        // The translator does not place them so; seen once, it is noted.
        if (((w[3] >> 23) & 1) != 0 || ((w[1] >> 31) & 1) != 0) {
            static bool noted = false;
            if (!noted) {
                noted = true;
                LOG_WARN(kLog, "compute program at %#llx writes a buffer placed per thread (descriptor %08x %08x "
                               "%08x %08x): its elements are not placed so",
                         address, w[0], w[1], w[2], w[3]);
            }
        }
    }
    // What it can read has to be current in the card's copy of the memory (as for draws, DrawOne).
    static const bool touch_analysed = Config::Get().gpu_touch_analysed;
    static const bool touch_audit = Config::Get().gpu_touch_audit;
    if (!touch_analysed || touch_audit) {
        TouchFrom(s, user_data, touch_analysed ? kSideOther : kSideReal);
    }
    if (touch_analysed || touch_audit) {
        AskProgram(s, &program.info.resources, user_data, touch_analysed ? kSideReal : kSideOther);
    }
    Gcn::ComputeSetup setup = ComputeSetupOf(sh, program);
    u64 key = 0xCBF29CE484222325ull;
    for (u32 k = 0; k < 3; ++k) {
        key = Mix(key, setup.threads[k]);
    }
    key = Mix(Mix(Mix(key, setup.group_number_axes), setup.first_system_register), setup.shared_words);
    key = Mix(key, setup.lockstep ? 1 : 0);
    if (Config::Get().gpu_debug_cs == address && Config::Get().gpu_debug_reg < 254) { // test runs
        setup.debug_at = Config::Get().gpu_debug_at + 1;
        setup.debug_register = Config::Get().gpu_debug_reg + 1 + (Config::Get().gpu_debug_int ? 256 : 0);
    }
    key = Mix(Mix(key, setup.debug_at), setup.debug_register);
    struct Found {
        Target* target;
        u32 aspect;
        Textures::Shape shape;
        bool written;
    };
    Found found_targets[Gcn::kMaxProgramTextures] = {};
    for (size_t i = 0; i < textures.size(); ++i) {
        Found& f = found_targets[i];
        f.shape = Textures::ShapeOf(textures[i]);
        f.target = FindTarget(s, f.shape, &f.aspect);
        for (const Gcn::ImageUse& use : program.info.uses) {
            f.written = f.written || (use.texture == static_cast<s16>(i) && (use.how & Gcn::kUseStore) != 0);
        }
        // A picture of another format at that address is another use of the same memory: writing
        // 16-bit float light into the 8-bit final picture would cut every dark value to zero.
        const bool other_format = f.written && f.target != nullptr && !f.target->depth &&
                                  f.shape.format != VK_FORMAT_UNDEFINED &&
                                  f.target->format != f.shape.format;
        if (f.written && (f.target == nullptr || other_format)) {
            f.target = NewWritten(s, f.shape);
            f.aspect = kAspectColour;
        }
        if (f.written && f.target != nullptr && (f.target->depth || !f.target->general)) {
            if (f.target->depth) {
                f.target = nullptr; // a compute program writing a depth picture: not provided
            } else {
                Flush(s); // its texture views were handed out with another layout
                f.target->general = true;
                for (auto& [view_key, view] : f.target->texture_views) {
                    if (view.slot != 0) { // slot 0 belongs to the stand-in
                        s.textures.ReplaceView(view.slot, view.view, VK_IMAGE_LAYOUT_GENERAL, false);
                    }
                }
            }
        }
        if (f.written && f.target != nullptr && !f.target->order_warned && f.shape.select[1] >= 4 &&
            OrderWrittenThrough(f.shape) != f.target->swap) {
            // Not provided: the write would have to reorder its components in the program.
            f.target->order_warned = true;
            LOG_WARN(kLog, "the compute program at %#llx writes the picture at %#llx through component order "
                           "%u, and the picture has order %u: its colours come out exchanged",
                     address, f.shape.address, OrderWrittenThrough(f.shape), f.target->swap);
        }
        setup.texture_kind[i] = f.target == nullptr            ? (f.written ? Gcn::kTextureNone : Textures::Kind(textures[i]))
                                : f.aspect == kAspectStencil ? Gcn::kTextureUint
                                : f.shape.type == 13          ? Gcn::kTextureArray
                                                              : Gcn::kTexture2D;
        if (Config::Get().gpu_zero_texture != 0 && f.shape.address == Config::Get().gpu_zero_texture) {
            setup.texture_kind[i] = Gcn::kTextureNone; // test runs: what this texture brings to the picture
        }
        if (slot_report && f.target == nullptr && setup.texture_kind[i] == Gcn::kTextureNone) {
            NoteMalformedTexture(s, "cs", 2, address, static_cast<u32>(i), program.info.resources,
                                 s.compute_descriptors[i], textures[i]);
        }
        key = Mix(key, setup.texture_kind[i]);
        if (s.frame == Chosen(s, Config::Get().gpu_trace) && Config::Get().gpu_trace_dispatch == address) {
            LOG_INFO(kLog, "trace dispatch %#llx: texture %zu at %#llx, %ux%u, type %u, format %u/%u, %s, kind %u",
                     address, i, f.shape.address, f.shape.width, f.shape.height, f.shape.type,
                     (textures[i].w[1] >> 20) & 0x3F, (textures[i].w[1] >> 26) & 0xF,
                     f.target != nullptr ? "a picture drawn on the card" : "a texture from memory",
                     setup.texture_kind[i]);
        }
    }
    if (s.broken) {
        return;
    }
    auto found = program.variants.find(key);
    if (found == program.variants.end()) {
        found = program.variants.emplace(std::piecewise_construct, std::forward_as_tuple(key),
                                         std::forward_as_tuple()).first;
        ComputeVariant& variant = found->second;
        // The cache of compute programs (Prepared): the record this program and state make, and
        // the pipeline the helpers prepared from it when an earlier run kept it.
        std::vector<u8> record;
        u64 record_hash = 0, record_hash_at = 0; // RecordHash, RecordHashAt
        if (Config::Get().gpu_shader_cache && setup.debug_at == 0) { // gpu_debug_cs: its own translation

            if (const u32 code_bytes = CodeBytes(address); code_bytes != 0) {
                record = RecordOf(address, setup, reinterpret_cast<const u8*>(address), code_bytes);
                record_hash = RecordHash(record);
                record_hash_at = RecordHashAt(record);
            }
        }
        // A program that reads its own address has a record of its own for this place; any
        // other is found by the record that leaves the address out.
        auto at = s.prepared.find(record_hash_at);
        if (at == s.prepared.end()) {
            at = s.prepared.find(record_hash);
        }
        Prepared* prepared = nullptr;
        if (!record.empty() && at != s.prepared.end()) {
            LARGE_INTEGER taken_from;
            QueryPerformanceCounter(&taken_from);
            s.prepared_waited += TakePrepared(s, *at->second) ? 1 : 0;
            s.compute_create_ms += MillisecondsSince(taken_from);
            Prepared& p = *at->second;
            prepared = p.pipeline != VK_NULL_HANDLE && (!p.uses_address || p.address == address) ? &p : nullptr;
        }
        Gcn::Translation translation; // when none was prepared
        if (prepared != nullptr) {
            variant.pipeline = prepared->pipeline;
            variant.ok = true;
            variant.stores_formatted = prepared->stores_formatted;
            variant.stored = prepared->stored;
            ++s.compute_translated;
            const bool ahead = !prepared->record.empty();
            ++(ahead ? (prepared->scanned ? s.scan_used : s.foreseen_used)
                     : prepared->file.empty() ? s.copies_used : s.prepared_used);
            if (ahead && !prepared->kept) {
                prepared->kept = true; // the next runs prepare it at start
                s.records_kept += KeepRecord(prepared->uses_address ? record_hash_at : record_hash, record) ? 1 : 0;
            }
            NoteFlow(address, prepared->flow_fallback);
            LOG_INFO(kLog, "compute program %#llx (%08X): %u instructions, %u block(s), %zu words of SPIR-V, "
                           "groups of %ux%ux%u, %zu texture(s), %zu written, %zu buffer(s) written%s, ready (%s; "
                           "the driver took %.0f ms)",
                     address, program.info.hash, prepared->instructions, prepared->blocks, prepared->words,
                     setup.threads[0], setup.threads[1], setup.threads[2], textures.size(), prepared->stored.size(),
                     program.info.resources.written_buffers.size(),
                     program.info.resources.written_unknown ? " and one whose place is not known (slow writes)" : "",
                     ahead                    ? "seen ahead in the command buffer"
                     : prepared->file.empty() ? "the same program elsewhere, made before"
                                              : "prepared from the cache",
                     prepared->driver_ms);
        } else {
            // A program without textures that the game's files did not give (packs_ready): the look
            // ahead in the command buffers, skipped on that account, is back on for the rest of the
            // run, as it was before 21/11/2026 (review of 21/11: a program outside the packs, or a
            // record lost from the cache, would otherwise be made here at its first use every run).
            if (s.packs_ready && !s.foresee_back && textures.empty() && !record.empty() && at == s.prepared.end()) {
                s.foresee_back = true;
                LOG_WARN(kLog, "compute program %#llx (%08X) was not among those made from the game's files: the look "
                               "ahead in the command buffers runs again from now on",
                         address, program.info.hash);
            }
            LARGE_INTEGER start;
            QueryPerformanceCounter(&start);
            translation = Gcn::TranslateComputeProgram(address, setup);
            s.translate_ms += MillisecondsSince(start);
            NoteFlow(address, translation.flow_fallback);
        }
        if (prepared != nullptr) {
            // Taken from the cache above.
        } else if (!translation.ok) {
            LOG_WARN(kLog, "compute program at %#llx is not translated: %s", address,
                     translation.error.c_str());
            DumpRefused("cs", address);
            ++s.compute_failed;
        } else {
            if (Config::Get().shader_dump) {
                DumpShader("cs", address, key, translation.spirv);
                char setup_text[48]; // the group's shape and its shared memory, for the census of programs
                std::snprintf(setup_text, sizeof(setup_text), "_g%ux%ux%u_lds%u", setup.threads[0], setup.threads[1],
                              setup.threads[2], setup.shared_words);
                DumpCode("gcn", "cs", address, setup_text);
            }
            // Made here and now: the game waits for the driver once per program.
            double driver_ms = 0;
            OverrideSpirv(address, &translation.spirv);
            const VkShaderModule module = CreateModule(s, translation.spirv);
            if (module != VK_NULL_HANDLE) {
                VkComputePipelineCreateInfo info{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
                info.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
                info.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
                info.stage.module = module;
                info.stage.pName = "main";
                info.layout = s.layout;
                info.flags = s.g->pipeline_stats ? VK_PIPELINE_CREATE_CAPTURE_STATISTICS_BIT_KHR : 0;
                LARGE_INTEGER made_from;
                QueryPerformanceCounter(&made_from);
                const VkResult result = Vk::vkCreateComputePipelines(s.g->device, s.pipeline_cache, 1, &info,
                                                                     nullptr, &variant.pipeline);
                driver_ms = MillisecondsSince(made_from);
                if (s.g->pipeline_stats && result == VK_SUCCESS) {
                    LogPipelineStats(s.g->device, variant.pipeline, address);
                }
                s.compute_create_ms += driver_ms;
                Vk::vkDestroyShaderModule(s.g->device, module, nullptr);
                if (result != VK_SUCCESS) {
                    LOG_WARN(kLog, "vkCreateComputePipelines for %#llx: %s", address, Vk::ResultName(result));
                    variant.pipeline = VK_NULL_HANDLE;
                }
            }
            variant.ok = variant.pipeline != VK_NULL_HANDLE;
            variant.stores_formatted = translation.stores_formatted;
            variant.stored = translation.stored;
            s.compute_translated += variant.ok ? 1 : 0;
            if (variant.ok && !record.empty()) {
                // Copies of the program elsewhere take this pipeline (unless it reads its own
                // address: then its record is this place's alone), and the next runs prepare it
                // at start.
                const u64 kept_hash = translation.uses_address ? record_hash_at : record_hash;
                auto made = std::make_unique<Prepared>();
                made->hash = kept_hash;
                made->pipeline = variant.pipeline;
                made->address = address;
                made->uses_address = translation.uses_address;
                made->stores_formatted = translation.stores_formatted;
                made->stored = translation.stored;
                made->instructions = translation.instructions;
                made->blocks = translation.blocks;
                made->words = translation.spirv.size();
                made->flow_fallback = translation.flow_fallback;
                made->driver_ms = driver_ms;
                made->state.store(Prepared::kDone, std::memory_order_relaxed);
                s.prepared.emplace(kept_hash, std::move(made));
                if (KeepRecord(kept_hash, record)) {
                    ++s.records_kept;
                }
            }
            LOG_INFO(kLog, "compute program %#llx (%08X): %u instructions, %u block(s), %zu words of SPIR-V, "
                           "groups of %ux%ux%u, %zu texture(s), %zu written, %zu buffer(s) written%s, %s (the driver "
                           "took %.0f ms)",
                     address, program.info.hash, translation.instructions, translation.blocks, translation.spirv.size(),
                     setup.threads[0], setup.threads[1], setup.threads[2], textures.size(),
                     translation.stored.size(), program.info.resources.written_buffers.size(),
                     program.info.resources.written_unknown ? " and one whose place is not known (slow writes)" : "",
                     variant.ok ? "ready" : "refused by the card", driver_ms);
        }
    }
    const ComputeVariant& variant = found->second;
    if (!variant.ok) {
        leave("not translated");
        return;
    }
    if (variant.stores_formatted && !program.format_warned) {
        for (const std::array<u32, 4>& w : written_buffers) {
            const u32 data_format = (w[3] >> 15) & 0xF;
            if (data_format >= 6 && data_format <= 9) {
                // Gcn::Translation::stores_formatted: the packed formats are not converted.
                program.format_warned = true;
                LOG_WARN(kLog, "compute program at %#llx writes through a buffer format, and one of its buffers "
                               "has the packed format %u/%u, which is not converted: nothing is written to it",
                         address, data_format, (w[3] >> 12) & 7);
                DumpRefused("cs", address);
                break;
            }
        }
    }
    Gcn::ShaderConstants constants{};
    std::memcpy(constants.vertex_user_data, user_data, sizeof(constants.vertex_user_data));
    constants.memory_base = static_cast<u32>(s.memory_base);
    constants.memory_last_word = static_cast<u32>(s.memory_size / 4 - 1);
    for (size_t i = 0; i < textures.size(); ++i) {
        const Found& f = found_targets[i];
        u32 slot = 0;
        if (f.target != nullptr) {
            slot = TargetSlot(s, *f.target, f.shape, f.aspect);
        } else if (setup.texture_kind[i] != Gcn::kTextureNone) {
            slot = TextureSlot(s, textures[i], true, false, trace_textures ? s.compute_descriptors[i] : 0);
            NoteTextureUse(s, textures[i]);
        }
        if (slot == 0) {
            NoteStandIn(s, f.target != nullptr ? f.shape : Textures::ShapeOf(textures[i]),
                        f.target != nullptr                           ? kWhyView
                        : setup.texture_kind[i] == Gcn::kTextureNone ? kWhyKind
                                                                      : kWhyRoom,
                        "compute", address);
        }
        constants.texture_slot[i] = static_cast<u16>(slot);
    }
    for (size_t i = 0; i < samplers.size(); ++i) {
        const bool compare = program.info.resources.samplers[i].compare != 0;
        u32 slot = s.textures.KnownSamplerSlot(samplers[i], compare);
        if (slot == Textures::Cache::kUnknownSampler) {
            Flush(s, 2);
            slot = s.textures.SamplerSlot(samplers[i], compare);
        }
        constants.sampler_slot[i] = static_cast<u8>(slot);
    }
    std::array<VkImageView, Gcn::kStorageSlots> written;
    written.fill(WrittenView(s, s.written_stand_in, 0));
    for (size_t n = 0; n < variant.stored.size() && n < Gcn::kStorageSlots; ++n) {
        const Found& f = found_targets[variant.stored[n]];
        if (f.target != nullptr) {
            written[n] = WrittenView(s, *f.target, f.shape.first_level);
        }
    }
    const VkDescriptorSet written_set = WrittenSet(s, written);
    if (written_set == VK_NULL_HANDLE || s.broken) {
        leave("no descriptor set left");
        return;
    }
    // compute_check (docs/compute-check.md): the gate, the probe, then a wait for the card and the
    // interpreter over the sampled groups.
    std::unique_ptr<ComputeCheck> check;
    if (Config::Get().compute_check && WantComputeCheck(s, program, setup, key) &&
        ProbeCompute(s, address, program, setup, user_data)) {
        check = std::make_unique<ComputeCheck>();
        const u32 direct[3] = {groups_x, groups_y, groups_z};
        if (!PrepareComputeCheck(s, address, program, setup, sh, direct, indirect_args, key, written_buffers,
                                 check.get())) {
            check.reset();
        }
        if (s.broken) {
            return;
        }
    }
    if (!s.recording) {
        BeginRecording(s);
    }
    EndScope(s);
    if (check) {
        RecordCheckInputs(s, *check);
    }
    // Compute programs that read what the dispatch before them wrote, with no packet between
    // them asking to wait: 03E4B72E reads what E902349D wrote (names as in the game's shader
    // files; found by Castlesea, which keeps a barrier there). On the card, dispatches without
    // a barrier between them may run at the same time, so these wait. A barrier before every
    // dispatch that follows a write would cost about 5 ms a frame at the dock (600 barriers,
    // 16/11 measurement), and comparing the buffers dispatches use does not tell them apart:
    // the particle programs all write one large buffer, each its own part.
    constexpr u32 kWaitForDispatchesBefore[] = {0x03E4B72Eu};
    const bool consumer = std::find(std::begin(kWaitForDispatchesBefore), std::end(kWaitForDispatchesBefore),
                                    program.info.hash) != std::end(kWaitForDispatchesBefore);
    if (s.sync_asked || consumer || Config::Get().gpu_barrier_every_dispatch) {
        ComputeBarrier(s);
    }
    MarkTime(s, true);
    ++PassWork(s, s.pass_number, true);
    if (program.info.writes_memory) {
        s.compute_wrote = true;
        s.batch_writes = true; // the game may read what it writes once it is told the batch has run
        s.batch_unknown = s.batch_unknown || program.info.resources.written_unknown;
        if (program.info.resources.written_unknown && s.census) {
            (s.in_ring ? s.census_ring : s.census_drawing).unknown = true;
        }
    }
    if (s.memory != s.host_memory && !program.info.resources.written_unknown) {
        if (s.frame == Chosen(s, Config::Get().gpu_trace) && Config::Get().gpu_trace_dispatch == address &&
            !written_buffers.empty()) {
            const std::array<u32, 4>& w = written_buffers[0];
            s.traced_written = w[0] | (static_cast<u64>(w[1] & 0xFF) << 32);
        }
        const std::vector<std::pair<u64, u64>> back = WrittenRanges(s, written_buffers);
        s.copy_back.insert(s.copy_back.end(), back.begin(), back.end()); // back to the game afterwards
        for (const auto& [at, end] : back) { // (start, end)
            MakeResident(s, at, end - at, false, "a compute program's writes"); // gpu_mirror_sparse
            CensusNote(s, true, at, end - at);
        }
    }
    if (s.written_stand_in.layout != VK_IMAGE_LAYOUT_GENERAL) {
        MoveTo(Direct(s), s.written_stand_in, VK_IMAGE_LAYOUT_GENERAL, false);
    }
    for (size_t i = 0; i < textures.size(); ++i) {
        const Found& f = found_targets[i];
        if (f.target != nullptr) {
            ClearFresh(Direct(s), *f.target);
            MoveTo(Direct(s), *f.target, ReadLayout(*f.target));
            if (f.written) {
                f.target->written = ++s.draw_counter;
                f.target->written_in_frame = s.frame;
            }
        }
    }
    // gpu_program_times (with gpu_times): the card's clock is read right before and right after the
    // dispatch, which makes each one wait for the ones before it: the times are each program alone.
    const bool timed_alone = Config::Get().gpu_program_times && s.time_marks.size() + 3 < kTimeMarks;
    if (timed_alone) {
        MarkTime(s, true, true, address);
        s.program_names[address] = program.info.hash;
    }
    if (s.frame == s.moment_frame && slot_report) {
        for (u32 i = 0; i < textures.size(); ++i) {
            AppendSlotBinding(s, "cs", address, 0, i, constants.texture_slot[i], setup.texture_kind[i],
                              found_targets[i].target != nullptr, s.compute_descriptors[i], textures[i]);
        }
    }
    const VkDescriptorSet sets[3] = {s.memory_set, s.texture_set, written_set};
    Vk::vkCmdBindDescriptorSets(Direct(s), VK_PIPELINE_BIND_POINT_COMPUTE, s.layout, 0, 3, sets, 0, nullptr);
    Vk::vkCmdPushConstants(Direct(s), s.layout, kAllStages, 0, sizeof(constants), &constants);
    Vk::vkCmdBindPipeline(Direct(s), VK_PIPELINE_BIND_POINT_COMPUTE, variant.pipeline);
    if (indirect) {
        AskRange(s, indirect_args, 12); // counts the game wrote itself reach the card's copy in time
        Vk::vkCmdDispatchIndirect(Direct(s), s.memory, indirect_args - s.memory_base);
        ++s.frame_indirect;
    } else {
        Vk::vkCmdDispatch(Direct(s), groups_x, groups_y, groups_z);
    }
    if (timed_alone) {
        MarkTime(s, true, true);
    }
    ++s.recorded_draws;
    ++s.frame_dispatches;
    // An indirect dispatch: bit 63 and the address of its three counts in the game's memory.
    s.recorded.push_back({0, address, indirect ? (1ull << 63) | indirect_args
                                               : static_cast<u64>(groups_x) | (static_cast<u64>(groups_y) << 20) |
                                                     (static_cast<u64>(groups_z) << 40)});
    if (tracing) {
        LOG_INFO(kLog, "trace     dispatch of %#llx over %ux%ux%u groups: run", address, groups_x, groups_y,
                 groups_z);
        if (Config::Get().gpu_trace_buffers) { // its user data, and the tables they point at, as they are
            const u32* data = &sh[0x240];
            std::string words;
            for (u32 n = 0; n < 16; ++n) {
                char part[12];
                std::snprintf(part, sizeof(part), " %08x", data[n]);
                words += part;
            }
            LOG_INFO(kLog, "        user data:%s", words.c_str());
            for (u32 i = 0; i + 1 < 16; ++i) {
                const u64 table = data[i] | (static_cast<u64>(data[i + 1] & 0xFFFF) << 32);
                if ((table & 3) != 0 || table < s.memory_base || table + 4 * 32 > s.memory_base + s.memory_size) {
                    continue;
                }
                const u32* w = reinterpret_cast<const u32*>(table);
                words.clear();
                for (u32 n = 0; n < 32; ++n) {
                    char part[12];
                    std::snprintf(part, sizeof(part), " %08x", w[n]);
                    words += part;
                }
                LOG_INFO(kLog, "        s%u table at %#llx, words 0..31:%s", i, table, words.c_str());
            }
        }
    }
    if (tracing && Config::Get().gpu_trace_dispatch == address && Config::Get().gpu_probe_x != ~0u &&
        s.probe_buffer != VK_NULL_HANDLE) {
        // gpu_probe with gpu_trace_dispatch: what the program left at the pixel of every picture it
        // writes, right after it ran (logged as "after draw 9999"; the pictures may be drawn into
        // again later in the frame).
        for (size_t i = 0; i < textures.size(); ++i) {
            const Found& f = found_targets[i];
            if (f.target == nullptr || !f.written || f.target->depth || s.probes.size() + 1 > kMostProbes) {
                continue;
            }
            Target& picture = *f.target;
            MoveTo(Direct(s), picture, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
            const u32 x = static_cast<u32>(static_cast<u64>(Config::Get().gpu_probe_x) * picture.width / kWidth);
            const u32 y = static_cast<u32>(static_cast<u64>(Config::Get().gpu_probe_y) * picture.height / kHeight);
            VkBufferImageCopy region{};
            region.bufferOffset = 16 * s.probes.size();
            region.imageSubresource = VkImageSubresourceLayers{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            region.imageOffset = VkOffset3D{static_cast<s32>(x < picture.width ? x : picture.width - 1),
                                            static_cast<s32>(y < picture.height ? y : picture.height - 1), 0};
            region.imageExtent = VkExtent3D{1, 1, 1};
            Vk::vkCmdCopyImageToBuffer(Direct(s), picture.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                                       s.probe_buffer, 1, &region);
            s.probes.push_back({s.pass_number, 9999, picture.address, picture.format, x, y, picture.swap});
        }
    }
    if (check) {
        RecordCheckOutputs(s, *check);
        LARGE_INTEGER start;
        QueryPerformanceCounter(&start);
        Flush(s); // wait 2: the copies, the dispatch, and what it wrote back in the game's pages
        s.compute_check.ms += MillisecondsSince(start);
        if (!s.broken) {
            FinishComputeCheck(s, address, program, *check);
        }
    }
}

// Writes what was read back as local\captures\gpu-<name>.png (`moment`: moment-<name>.png, with
// the files of the F8 report; `data`: the pixels, when not the readback buffer's).
// `half`: at half the width and height (each pixel the mean of four), a quarter of the file.
void SavePicture(State& s, const std::wstring& name, bool moment = false, const u8* data = nullptr, bool half = false) {
    const u32 width = half ? kWidth / 2 : kWidth, height = half ? kHeight / 2 : kHeight;
    std::vector<u32> pixels(static_cast<size_t>(width) * height);
    const bool fourth = !moment && Config::Get().gpu_save_alpha; // the fourth channel as grey, instead of the colours
    data = data != nullptr ? data : s.readback_data;
    for (size_t i = 0; i < pixels.size() && !half; ++i) {
        const u8* p = data + 4 * i;
        pixels[i] = fourth ? 0xFF000000u | (p[3] * 0x010101u)
                           : 0xFF000000u | (static_cast<u32>(p[0]) << 16) | (static_cast<u32>(p[1]) << 8) | p[2];
    }
    for (u32 y = 0; y < height && half; ++y) {
        for (u32 x = 0; x < width; ++x) {
            const u8* a = data + 4 * (static_cast<size_t>(2 * y) * kWidth + 2 * x);
            const u8* b = a + 4ull * kWidth;
            u32 sum[3];
            for (u32 c = 0; c < 3; ++c) {
                sum[c] = (a[c] + a[4 + c] + b[c] + b[4 + c] + 2u) / 4u;
            }
            pixels[static_cast<size_t>(y) * width + x] = 0xFF000000u | (sum[0] << 16) | (sum[1] << 8) | sum[2];
        }
    }
    const std::wstring folder = Config::Get().root_dir + L"\\local\\captures";
    std::error_code ignored;
    std::filesystem::create_directories(folder, ignored);
    // Encoding and writing take about 0.6 s: on a thread of their own, so that test runs that
    // save pictures (gpu_save_every) do not show it as a hitch of the game.
    const wchar_t* kind = moment ? L"moment-" : L"gpu-";
    try {
    std::thread([pixels = std::move(pixels), path = folder + L"\\" + kind + name + L".png", frame = s.frame, name, kind,
                 width, height] {
        static std::mutex one_at_a_time; // a burst of pictures (F8) is encoded one after the other
        std::lock_guard guard(one_at_a_time);
        if (Png::Write(path, pixels.data(), width, height)) {
            LOG_INFO(kLog, "frame %llu saved as local\\captures\\%ls%ls.png", frame, kind, name.c_str());
        } else {
            LOG_WARN(kLog, "the picture could not be saved");
        }
    }).detach();
    } catch (...) { // no thread could be made: nothing may be thrown across the game's code
        LOG_WARN(kLog, "the picture could not be saved: no thread");
    }
}

// The name of a moment picture: <first frame>-p<n>, n counted from that frame.
std::wstring MomentPictureName(const State& s, u64 frame) {
    return std::to_wstring(s.moment_first) + L"-p" + std::to_wstring(frame - s.moment_first);
}

// F8 (moment_report): local\captures\moment-<frame>-drawn.txt, what this frame drew and what it did
// not draw as the game asked. Called at the frame's end, with its counts still there.
void WriteMoment(State& s) {
    const std::wstring folder = Config::Get().root_dir + L"\\local\\captures";
    std::error_code ignored;
    std::filesystem::create_directories(folder, ignored);
    const std::wstring path = folder + L"\\moment-" + std::to_wstring(s.frame) + L"-drawn.txt";
    FILE* out = _wfopen(path.c_str(), L"wb");
    if (out == nullptr) {
        LOG_WARN("moment", "cannot write %ls", path.c_str());
        return;
    }
    const Textures::Cache::Use use = s.textures.Usage();
    const Target* shown = s.shown != nullptr ? s.shown : s.last_colour;
    std::fprintf(out, "frame=%llu second=%.1f\n", s.frame, static_cast<double>(Log::Milliseconds()) / 1000.0);
    std::fprintf(out, "draws=%u clears=%u dispatches=%u draws_that_draw_nothing=%u\n", s.frame_draws, s.frame_clears,
                 s.frame_dispatches, s.frame_nothing);
    std::fprintf(out, "left_out: waiting=%u (vertex program %u, pixel program %u, a texture's pixels %u, pipeline %u) "
                      "no_vertex_program=%u no_pixel_program=%u other=%u dispatches=%u\n",
                 s.frame_waiting, s.frame_waiting_cause[0], s.frame_waiting_cause[1], s.frame_waiting_cause[2],
                 s.frame_waiting_cause[3], s.frame_no_vertex, s.frame_no_pixel, s.frame_other, s.frame_dispatches_left);
    std::fprintf(out, "texture_slots_in_use=%u of %u; so far: %u views of pictures left without a slot, %u views in a "
                      "slot a texture gave back, %u textures without a slot or not readable, %u slots given back\n",
                 use.flat, s.textures.FlatCapacity(), use.views_refused, use.views_reused, use.refused, use.given_back);
    if (Config::Get().moment_texture_slots) {
        std::fprintf(out, "texture_slot_details: flat_views=%u flat_given_back=%u volume_given_back=%u "
                          "pending=%zu resident_guest_bytes=%llu\n",
                     use.view_slots, s.textures.FlatGivenBack(), use.given_back - s.textures.FlatGivenBack(),
                     s.textures.Pending(), s.textures.ResidentBytes());
    }
    std::fprintf(out, "pictures_drawn_into=%zu pipelines_made=%u compute_programs=%zu\n", s.targets.size(), s.made.load(),
                 s.compute_programs.size());
    const char* upscaler = UsesFsr(s) ? "fsr" : "dlss";
    std::fprintf(out, "%s=%s draws_shifted_by_%s=%u sharpness=%u (the pictures are as the player saw them: sharpened "
                      "by that much, with the game's Brightness)\n",
                 upscaler, Host::Upscaler::Ready(s.upscaler) ? "on" : "off", upscaler,
                 s.upscaler_jittered_frame == s.frame ? s.upscaler_jittered_draws : 0,
                 Config::Get().sharpness);
    if (shown != nullptr) {
        std::fprintf(out, "shown_picture=%#llx %ux%u vulkan_format=%d\n", shown->address, shown->width, shown->height,
                     static_cast<int>(shown->format));
    }
    std::vector<std::pair<std::string, State::MomentCount>> notes(s.moment_notes.begin(), s.moment_notes.end());
    std::sort(notes.begin(), notes.end(), [](const auto& a, const auto& b) { return a.second.count > b.second.count; });
    std::fprintf(out, "\nNot drawn as the game asked (%zu kinds):\n", notes.size());
    if (notes.empty()) {
        std::fprintf(out, "nothing: every draw and dispatch of this frame had its programs, textures and pictures\n");
    }
    for (const auto& [what, note] : notes) {
        if (note.pass == 0) {
            std::fprintf(out, "%6u x  %s (compute)\n", note.count, what.c_str());
        } else {
            std::fprintf(out, "%6u x  %s (first in pass %u, into the picture at %#llx)\n", note.count, what.c_str(),
                         note.pass, note.target);
        }
    }
    std::fprintf(out, "\nPictures: moment-%llu-p0.png to p%llu.png, this frame and the %llu after it as the game "
                      "finished them (p0 at 1920x1080, the others at half that; before the window's size and the FPS "
                      "counter)\n",
                 s.frame, kMomentPictures - 1, kMomentPictures - 1);
    std::fprintf(out, "Every pass and draw of this frame: moment-%llu-draws.txt (draws the game sends as indirect "
                      "draws are not in it)\nBefore the mark: moment-%llu-b<n>.png (the picture n frames before, 480x270), "
                      "-sound.wav (the last 30 s), -input.txt (the controller), -save (the saves at that moment)\n",
                 s.frame, s.frame);
    std::fclose(out);
    if (!s.moment_draws.empty()) {
        const std::wstring draws = folder + L"\\moment-" + std::to_wstring(s.frame) + L"-draws.txt";
        if (FILE* list = _wfopen(draws.c_str(), L"wb")) {
            std::fwrite(s.moment_draws.data(), 1, s.moment_draws.size(), list);
            std::fclose(list);
        }
    }
    std::string().swap(s.moment_draws); // its room goes back
    LOG_INFO("moment", "what frame %llu drew: %zu kinds of things not drawn as asked, in local\\captures\\moment-%llu-drawn.txt",
             s.frame, notes.size(), s.frame);
    s.moment_notes.clear();
}

// frame_generation (docs/dlss.md "Frame generation"), as the frame's picture goes into the window's
// image: tells the kit whether to make a picture before this one, and gives it the HUD-less copy
// (FrameGenerationPrepare) made the way the window's picture was (`picture`, `plain`, `gamma`,
// `sharpness`, `slot`: as BlitPresentedFrame has them): the same size, place, brightness and
// sharpening, so that where the two differ is the HUD (and the FPS pill). A frame the kit did not
// take (a film, a menu without the 3D scene, the upscaler stopped) is shown alone.
void FrameGenerationShow(State& s, VkCommandBuffer commands, const Target& picture,
                         const Host::Presenter::Target& window, bool plain, float gamma, float sharpness, u32 slot) {
    SsnFsrFgFrame frame{};
    frame.frame_id = s.frame;
    frame.generate = s.fg_prepared_frame == s.frame ? 1 : 0;
    // How many frames the kit is asked to make a picture before, every ten seconds: tells the port's
    // own "no" (no depth and motion taken this frame) from the kit's choice not to show one.
    {
        static u64 asked = 0, frames = 0, since = 0;
        ++frames;
        asked += frame.generate;
        const u64 now = Log::Microseconds();
        if (since == 0) {
            since = now;
        } else if (now - since >= 10'000'000) {
            LOG_INFO("frame.gen", "the kit was asked for a picture before %llu of the last %llu frames", asked, frames);
            asked = frames = 0;
            since = now;
        }
    }
    const VkRect2D place = FitRect(VkExtent2D{picture.width, picture.height}, window.extent);
    frame.rect_x = place.offset.x;
    frame.rect_y = place.offset.y;
    frame.rect_width = static_cast<s32>(place.extent.width);
    frame.rect_height = static_cast<s32>(place.extent.height);
    Target* source = s.fg_hudless_frame == s.frame ? s.fg_hudless[slot].get() : nullptr;
    if (frame.generate && source != nullptr && !s.fg_hudless_off &&
        (source->width != picture.width || source->height != picture.height)) {
        source = nullptr; // not the finished picture's size (it is in every scene seen so far)
    }
    if (frame.generate && source != nullptr && !s.fg_hudless_off) {
        std::unique_ptr<Target>& to = s.fg_hudless_window[slot];
        if (to != nullptr && (to->width != window.extent.width || to->height != window.extent.height ||
                              to->format != window.format)) {
            // A new window size: made again only right after the card was let finish for the kit's
            // own new size (the same frame), when neither picture is in use.
            if (s.fg_idle_frame != s.frame) {
                source = nullptr;
            } else {
                for (std::unique_ptr<Target>& old : s.fg_hudless_window) {
                    if (old != nullptr) {
                        DestroyUnusedImage(s.g->device, old->image, old->image_memory, old->layer_views);
                        s.target_bytes -= old->image_bytes;
                        old.reset();
                    }
                }
            }
        }
        if (source != nullptr && to == nullptr) {
            VkFormatProperties properties{};
            Vk::vkGetPhysicalDeviceFormatProperties(s.g->physical, window.format, &properties);
            constexpr VkFormatFeatureFlags kNeeds = VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT |
                                                    VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT |
                                                    VK_FORMAT_FEATURE_BLIT_DST_BIT;
            if ((properties.optimalTilingFeatures & kNeeds) != kNeeds) {
                s.fg_hudless_off = true;
                LOG_WARN(kLog, "frame generation: the window's format %d cannot be a picture of the port's; the kit "
                               "gets no HUD-less picture (the HUD may smear in its pictures)",
                         static_cast<int>(window.format));
                source = nullptr;
            } else {
                auto made = std::make_unique<Target>();
                made->width = window.extent.width;
                made->height = window.extent.height;
                made->format = window.format;
                if (!CreateTargetImage(s, made.get())) {
                    return;
                }
                to = std::move(made);
            }
        }
        if (source != nullptr && to != nullptr) {
            // The copy keeps the picture's shape only into the image marked as the window's: this
            // one is, for the time of the copy.
            MarkWindowImage(to->image, to->layer_views[0]);
            if (plain) {
                MoveTo(commands, *source, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
                MoveTo(commands, *to, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, false);
                Blit(commands, source->image, VkExtent2D{source->width, source->height}, to->image, window.extent);
            } else {
                const VkPipeline pipeline = s.fg_blit.Pipeline(s.g->device, window.format);
                MoveTo(commands, *source, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
                MoveTo(commands, *to, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, false);
                if (pipeline != VK_NULL_HANDLE) {
                    s.fg_blit.SetSource(s.g->device, slot, source->layer_views[0], source->layout);
                    s.fg_blit.Draw(commands, pipeline, slot, to->layer_views[0], window.extent, gamma, sharpness,
                                   VkExtent2D{source->width, source->height});
                } else {
                    source = nullptr;
                }
            }
            MarkWindowImage(window.image, window.view);
            to->fresh = false;
            MoveTo(commands, *to, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
            if (source != nullptr) {
                frame.hudless = SsnFsrImage{to->image, to->format, to->width, to->height, 1};
                frame.hudless_view = to->layer_views[0];
                frame.hudless_usage = TargetUsage(*s.g, *to);
            }
        }
    }
    Host::Upscaler::FrameGenerationFrame(frame);
}

// Final window and screenshot copies use the same gamma sampled once per frame. Raw target
// dumps below still use Blit directly.
void BlitPresentedFrame(State& s, VkCommandBuffer commands, Target& picture,
                        const Host::Presenter::Target* window, VkExtent2D capture_extent) {
    const bool capture = capture_extent.width != 0;
    float gamma = VideoOut::OutputGamma();
    // sharpness (percent): the final picture's pixels pushed away from their neighbours' mean; the
    // same pass as the gamma's.
    static const float sharpness_set = static_cast<float>(std::min<u32>(Config::Get().sharpness, 200)) / 100.0f;
    float sharpness = sharpness_set;
    VkPipeline window_pipeline = VK_NULL_HANDLE, capture_pipeline = VK_NULL_HANDLE;
    if (gamma != 1.0f || sharpness > 0.0f) {
        if (window) {
            window_pipeline = s.gamma_blit.Pipeline(s.g->device, window->format);
        }
        if (capture) {
            capture_pipeline = s.gamma_blit.Pipeline(s.g->device, s.capture_picture.format);
        }
        if ((window && window_pipeline == VK_NULL_HANDLE) || (capture && capture_pipeline == VK_NULL_HANDLE)) {
            gamma = 1.0f;
            sharpness = 0.0f;
        }
    }
    const bool plain = gamma == 1.0f && sharpness == 0.0f; // a plain copy
    if (gamma != s.last_output_gamma) {
        LOG_INFO(kLog, "VideoOut gamma applied: %.3f (frame %llu)", static_cast<double>(gamma), s.frame);
        s.last_output_gamma = gamma;
    }
    ClearFresh(commands, picture);
    // PresentAhead has finished frame N-2 by the time N is recorded. Present waits for its
    // own copies, so both paths can use the same two descriptor slots without updating in use.
    const u32 slot = static_cast<u32>(s.frame & 1);
    if (plain) {
        MoveTo(commands, picture, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    } else {
        MoveTo(commands, picture, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        s.gamma_blit.SetSource(s.g->device, slot, picture.layer_views[0], picture.layout);
    }
    const VkImageLayout output_layout = plain ? VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL
                                              : VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    const auto copy = [&](VkImage image, VkImageView view, VkExtent2D extent, VkPipeline pipeline) {
        if (plain) {
            Blit(commands, picture.image, VkExtent2D{picture.width, picture.height}, image, extent);
        } else {
            s.gamma_blit.Draw(commands, pipeline, slot, view, extent, gamma, sharpness,
                              VkExtent2D{picture.width, picture.height});
        }
    };
    if (window) {
        ImageBarrier(commands, window->image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED, output_layout);
        copy(window->image, window->view, window->extent, window_pipeline);
        VkImageLayout layout = output_layout;
        static const bool frame_generation = Config::Get().frame_generation != 0; // settings do not change in a run
        const bool generating = frame_generation && Host::Presenter::FrameGenerationOn();
        if (generating) {
            FrameGenerationShow(s, commands, picture, *window, plain, gamma, sharpness, slot);
        }
        static const bool show_fps = Config::Get().show_fps; // settings do not change while the game runs
        if (show_fps) { // over the window's image only: the pictures the tools read back stay as the game drew them
            // Always: when the gamma pass has just drawn into the image (the layout is already this
            // one), its writes still have to be ordered before this second pass's (review of 26/11).
            ImageBarrier(commands, window->image, VK_IMAGE_ASPECT_COLOR_BIT, layout, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
            layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
            if (generating) {
                // Frame generation: one pill, "<game's own> FPS | <shown> FG" (the shown ones count
                // the kit's own pictures, as the kit counts its presents). The owner's choice, 05/12/2026.
                s.fps_counter.DrawPair(s.g->device, commands, window->view, window->format, window->extent,
                                       Host::Presenter::GameFps(), Host::Presenter::ShownFps());
            } else {
                s.fps_counter.Draw(s.g->device, commands, window->view, window->format, window->extent,
                                   Host::Presenter::GameFps());
            }
        }
        ImageBarrier(commands, window->image, VK_IMAGE_ASPECT_COLOR_BIT, layout, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);
    }
    if (capture) {
        MoveTo(commands, s.capture_picture, output_layout, false);
        copy(s.capture_picture.image, s.capture_picture.layer_views[0], capture_extent, capture_pipeline);
        MoveTo(commands, s.capture_picture, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    }
}

// gpu_early_whole_look: the look at all of the game's memory for the next frame is asked on a
// helper thread as soon as the frame is handed to the window, while the game prepares the next
// one; the next frame's first batch waits for it (so no batch misses a page it found) and copies
// its pages. Pages written after the look went past them are found by the looks every batch makes
// (the parts written often, the parts its programs point at) or by the next frame's look.
bool EarlyWholeLook(State& s) {
    if (!Config::Get().gpu_early_whole_look || s.broken || s.memory == s.host_memory || s.memory == VK_NULL_HANDLE) {
        return false;
    }
    const u64 base = s.memory_base, size = s.memory_size;
    State* const state = &s;
    // gpu_look_read_only: the look only reads the marks of written pages and leaves them to the
    // batches' own looks, which take them (and the pages to the card); it may then run beside those
    // looks, and nothing waits for it.
    static const bool read_only = Config::Get().gpu_look_read_only;
    if (s.whole_pending) {
        // A look not taken yet (a frame with no batch) is not started again: a new one would drop
        // the pages it found, and its future's end would wait for it (review of 21/11/2026).
        return true;
    }
    s.whole_pages = std::async(std::launch::async, [base, size, state] {
        LARGE_INTEGER start;
        QueryPerformanceCounter(&start);
        std::vector<u64> found, pages(1u << 16);
        u64 from = base; // read only: the marks stay, so each question starts after the last page found
        for (;;) {
            const size_t count = read_only
                                     ? AddrSpace::PeekWrittenPages(from, base + size - from, pages.data(), pages.size())
                                     : AddrSpace::TakeWrittenPages(base, size, pages.data(), pages.size());
            if (read_only && count != 0) {
                from = pages[count - 1] + 0x1000;
            }
            for (size_t i = 0; i < count; ++i) {
                found.push_back(pages[i] - base);
            }
            if (count < pages.size()) {
                state->whole_look_us.fetch_add(static_cast<u64>(MillisecondsSince(start) * 1000.0),
                                               std::memory_order_relaxed);
                state->whole_looks.fetch_add(1, std::memory_order_relaxed);
                return found;
            }
        }
    });
    s.whole_pending = true;
    return true;
}

// The pages the look at the last frame's end found: into the copies, and the parts written often
// worked out again (as the look at the frame's start does).
void TakeEarlyWholeLook(State& s, std::vector<VkBufferCopy>& regions, SyncLookPace* pace) {
    if (!s.whole_pending) {
        return;
    }
    static const bool read_only = Config::Get().gpu_look_read_only;
    if (read_only && s.whole_pages.wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
        return; // gpu_look_read_only: nothing waits for it; its marks are used when it is done
    }
    s.whole_pending = false;
    const std::vector<u64> pages = s.whole_pages.get();
    if (!s.chunk_asked_frame.empty()) { // gpu_look_audit: the last look's pages, after a frame
        for (const u32 chunk : s.look_found) {
            if (s.chunk_asked_frame[chunk] >= s.look_found_frame) {
                ++s.look_by_programs;
            } else if (s.chunk_texture_frame[chunk] >= s.look_found_frame) {
                ++s.look_by_textures;
            }
        }
        s.look_pages += s.look_found.size();
        ++s.look_frames;
        s.look_found.clear();
        for (const u64 offset : pages) {
            s.look_found.push_back(static_cast<u32>(offset / kSyncChunk));
        }
        s.look_found_frame = s.frame;
    }
    const u32 owner = pace && !read_only ? pace->BeginLook() : 0;
    for (const u64 offset : pages) {
        CensusWake(s, offset / kSyncChunk);
        s.chunk_heat[offset / kSyncChunk] = SyncHeat();
        s.chunk_written[offset / kSyncChunk] = s.frame;
        if (read_only) {
            continue; // the pages stay noted as written: the batches' looks take them to the card
        }
        if (pace) {
            pace->FoundPage(offset, owner);
        }
        if (!regions.empty() && regions.back().srcOffset + regions.back().size == offset) {
            regions.back().size += 0x1000;
        } else {
            regions.push_back(VkBufferCopy{offset, offset, 0x1000});
        }
    }
    s.frame_synced_pages += read_only ? 0u : static_cast<u32>(pages.size());
    BuildHotRuns(s, pace);
}

// Each line uses raw totals so that the look kinds reconcile without rounding.
void LogSyncLookPace(State& s) {
    SyncLookPace::Totals& total = s.sync_look_pace.total;
    LARGE_INTEGER frequency;
    QueryPerformanceFrequency(&frequency);
    constexpr std::array<const char*, kSyncLookKindCount> names = {
        "whole fallback", "hot runs", "asked runs", "late_flags", "copy_back", "texture must_look", "mixed must_look"};
    u64 questions = 0, pages = 0;
    for (size_t i = 0; i < names.size(); ++i) {
        const SyncLookPace::Look& look = total.looks[i];
        LOG_INFO(kLog, "pace, written-page questions, %s (50 frames): %llu questions over %llu pages, "
                       "%llu pages found, %.3f ms a frame in TakeWrittenPages",
                 names[i], look.questions, look.spanned, look.found,
                 static_cast<double>(look.ticks) * 1000.0 / static_cast<double>(frequency.QuadPart) / 50);
        questions += look.questions;
        pages += look.spanned;
    }
    if (questions != s.pace_looks || pages != s.pace_looked_pages) {
        LOG_WARN(kLog, "pace, written-page question totals disagree: %llu of %llu questions, %llu of %llu pages",
                 questions, s.pace_looks, pages, s.pace_looked_pages);
    }
    LOG_INFO(kLog, "pace, written-page coverage in 50 frames: %llu syncs (%llu with late_flags), %llu hot sweeps, "
                   "%llu gap pages in asked runs, %llu gap pages in hot runs, %llu hot pages with unknown gaps. "
                   "Of mixed questions %llu over %llu pages included late_flags",
             total.syncs, total.with_late, total.hot_sweeps, total.asked_gap_pages, total.hot_gap_pages,
             total.hot_unknown_pages, total.mixed_with_late, total.mixed_with_late_pages);
    constexpr const char* history_names[] = {"first in frame", "repeat in same call", "repeat in later call"};
    for (u8 call = 0; call < kSyncCallKindCount; ++call) {
        for (u8 index = 0; index < kAskGap; ++index) {
            const auto& split = total.asks[call][index];
            LOG_INFO(kLog, "pace, asked chunks, %s, %s, %s (50 frames): %llu chunks over %llu pages, %llu pages found",
                     kSyncCallNames[call], index < kAskHistoryCount ? "quiet" : "hot",
                     history_names[index % kAskHistoryCount], split.ranges, split.spanned, split.found);
        }
        const auto& gap = total.asks[call][kAskGap];
        LOG_INFO(kLog, "pace, asked gaps, %s (50 frames): %llu pages spanned, %llu pages found",
                 kSyncCallNames[call], gap.spanned, gap.found);
    }
    for (u8 repeat = 0; repeat < 2; ++repeat) {
        const auto& split = total.late[repeat];
        LOG_INFO(kLog, "pace, late_flags %s in frame (50 frames): %llu ranges over %llu pages, %llu pages found",
                 repeat == 0 ? "first" : "repeat", split.ranges, split.spanned, split.found);
    }
    LOG_INFO(kLog, "pace, staging bytes per look in 50 frames (<64 KiB, 64..<512 KiB, 512 KiB..2 MiB, >2 MiB): "
                   "%llu, %llu, %llu, %llu looks. Per staging copy %llu, %llu, %llu, %llu. "
                   "%llu bytes staged (%llu from noted writes alone)",
             total.look_sizes[0], total.look_sizes[1], total.look_sizes[2], total.look_sizes[3],
             total.batch_sizes[0], total.batch_sizes[1], total.batch_sizes[2], total.batch_sizes[3],
             total.stage_bytes, total.noted_bytes);
    LOG_INFO(kLog, "pace, pages staged more than once in a frame: %llu pages, %llu extra page copies in 50 frames",
             total.repeated_pages, total.extra_page_copies);
    total = {};
}

// gpu_watch_*: the mean colour and the spread of the brightness of the watched part of a frame's
// picture, from its readback (8-bit RGBA rows of kWidth pixels), one log line a frame
// (tools/watch_dips.py reads them).
void LogWatch(const u8* data, u64 frame) {
    const Config::Settings& settings = Config::Get();
    double sum[3] = {}, light_sum = 0, light_squares = 0;
    for (u32 y = settings.gpu_watch_y; y < settings.gpu_watch_y + settings.gpu_watch_h; ++y) {
        const u8* row = data + 4ull * (static_cast<u64>(y) * kWidth + settings.gpu_watch_x);
        for (u32 x = 0; x < settings.gpu_watch_w; ++x) {
            const double r = row[4 * x], g = row[4 * x + 1], b = row[4 * x + 2];
            sum[0] += r;
            sum[1] += g;
            sum[2] += b;
            const double light = 0.2126 * r + 0.7152 * g + 0.0722 * b;
            light_sum += light;
            light_squares += light * light;
        }
    }
    const double n = static_cast<double>(settings.gpu_watch_w) * settings.gpu_watch_h;
    const double mean = light_sum / n;
    const double spread = light_squares / n - mean * mean;
    LOG_INFO(kLog, "watch frame %llu: mean colour %.1f %.1f %.1f, brightness spread %.1f", frame, sum[0] / n,
             sum[1] / n, sum[2] / n, spread > 0 ? std::sqrt(spread) : 0.0);
}

// frame_generation (docs/dlss.md "Frame generation"): the kit takes the window over, or makes its
// swapchain at a new size, only when the card is done with every batch of the port's (FinishAll):
// the window's images are then in nobody's hands and the queue is this thread's. Once at the start
// and once for each new window size; with the setting off, nothing.
bool FrameGenerationIdle(State& s) {
    static const bool frame_generation = Config::Get().frame_generation != 0; // settings do not change in a run
    if (!frame_generation || !Host::Presenter::FrameGenerationWantsIdle()) {
        return false;
    }
    FinishAll(s);
    s.fg_idle_frame = s.frame;
    return !s.broken;
}

// Whether this frame's end goes without waiting for the card (PresentAhead). Not when something
// has to be read from the finished frame here (a picture saved or watched, probes, traces, the
// checks against the interpreter), nor without the pieces the scheme rests on.
bool FrameAhead(const State& s) {
    const Config::Settings& c = Config::Get();
    return c.gpu_frame_ahead && c.gpu_async && c.gpu_late_writes && s.copy_back_pipeline != VK_NULL_HANDLE &&
           s.memory != VK_NULL_HANDLE && s.memory != s.host_memory && c.gpu_save == 0 && c.gpu_save_every == 0 &&
           c.gpu_trace == 0 && c.gpu_probe_x == ~0u && !c.compute_check &&
           !c.translator_check && !c.shader_dump && s.probes.empty() && s.traced_written == 0 &&
           !(c.button_icons_find && c.button_icons_find_all); // its F9 saves pictures at the frame's end (Present)
}

// The end of a frame without waiting for it: the copy of the frame's picture into the window is
// recorded after the frame's last commands and goes to the card with them, the window shows it
// when the card gets there, and the walker goes on to the next frame at once. It only waits for
// the frame before this one (ReleasePrevious), so the card is never more than one frame behind.
// Until 18/11/2026 the walker waited here for the whole frame: in the tunnel the card works
// about 11 ms on a frame and the walker 3, and a frame took 14; an experiment without the wait
// gave 12.
void PresentAhead(State& s, Host::Presenter::Target* deferred_window) {
    Host::Presenter::Target window;
    const bool show = !s.hide_frame && Host::Presenter::AcquireTarget(s.frame, &window, FrameGenerationIdle(s));
    // gpu_watch_*: the watched part is read back with the frame too, into one of two buffers, and
    // looked at when the frame has run: at the next frame's end (the flicker test runs this way).
    const Config::Settings& settings = Config::Get();
    const bool watch = settings.gpu_watch_w != 0 && settings.gpu_watch_h != 0 &&
                       settings.gpu_watch_x + settings.gpu_watch_w <= kWidth &&
                       settings.gpu_watch_y + settings.gpu_watch_h <= kHeight;
    const u32 slot = static_cast<u32>(s.frame & 1);
    const bool moment = MomentPicture(s); // F8: this frame's picture is kept, read back the same way
    const bool ring = RingOn() && !watch && !moment; // any other frame leaves a small picture for the ring
    const VkExtent2D kept = ring ? VkExtent2D{kRingWidth, kRingHeight} : VkExtent2D{kWidth, kHeight};
    if ((watch || moment || ring) && s.watch_buffer[slot] == VK_NULL_HANDLE) {
        void* data = nullptr;
        if (CreateHostBuffer(s, 4ull * kWidth * kHeight, VK_BUFFER_USAGE_TRANSFER_DST_BIT, &s.watch_buffer[slot], &data,
                             true)) {
            s.watch_data[slot] = static_cast<const u8*>(data);
        }
    }
    if (show || watch || moment || ring) {
        if (!s.recording) {
            BeginRecording(s);
        }
        EndScope(s);
        Target* picture = s.snapshot_frame == s.frame ? s.snapshot.get() : s.shown != nullptr ? s.shown : s.last_colour;
        if (picture == nullptr || picture->depth) { // nothing drawn in this frame: a dark picture
            picture = &s.blank;
            s.blank.fresh = false;
            MoveTo(Direct(s), s.blank, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, false);
            const VkClearColorValue dark{{0.10f, 0.11f, 0.14f, 1.0f}};
            const VkImageSubresourceRange whole{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
            Vk::vkCmdClearColorImage(Direct(s), s.blank.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &dark, 1, &whole);
        }
        const bool readback = (watch || moment || ring) && s.watch_data[slot] != nullptr;
        if (show || readback) {
            BlitPresentedFrame(s, Direct(s), *picture, show ? &window : nullptr, readback ? kept : VkExtent2D{});
        }
        if (show) {
            s.present_target = &window; // the batch waits for the window's picture and says when it is filled
        }
        if (readback) {
            VkBufferImageCopy region{};
            region.imageSubresource = VkImageSubresourceLayers{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            region.imageExtent = VkExtent3D{kept.width, kept.height, 1};
            Vk::vkCmdCopyImageToBuffer(Direct(s), s.capture_picture.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                                       s.watch_buffer[slot], 1, &region);
        }
    }
    if (s.recording) {
        Flush(s, 4);
    }
    // The look at the whole memory for the next frame starts only now, after the frame's last
    // batch, and runs while the picture goes to the window and the game prepares the next frame.
    // Started before that batch (as from 18/11 to 19/11/2026), the batch's own look at the memory
    // waited for it at once: about 2 ms of every frame.
    s.sync_whole_due = !EarlyWholeLook(s);
    s.present_target = nullptr;
    if ((show || deferred_window != nullptr) && !s.broken) {
        DrainSender(s); // send the frame's last batch before its present or VideoOut wait
        if (show && !s.broken) { // a failed submission: its picture's semaphore is never signaled
            if (deferred_window != nullptr) {
                *deferred_window = window;
            } else {
                Host::Presenter::PresentTarget(window);
            }
        }
    }
    ReleasePrevious(s);
    if (s.moment_due && s.watch_data[slot ^ 1] != nullptr) { // the frame before this one has run: its picture
        SavePicture(s, MomentPictureName(s, s.frame - 1), true, s.watch_data[slot ^ 1], s.frame - 1 != s.moment_first);
    }
    s.moment_due = false;
    if (s.ring_due && s.watch_data[slot ^ 1] != nullptr) { // ... or its small picture, for the ring
        RingKeep(s, s.watch_data[slot ^ 1], s.frame - 1);
    }
    s.ring_due = false;
    if (s.moment_before_due) { // F8: the frame before the mark is in the ring now
        s.moment_before_due = false;
        MomentBefore(s);
    }
    if (s.flying.empty()) { // this frame was waited for after all: its watch is there too
        if (watch && s.watch_data[slot] != nullptr) {
            LogWatch(s.watch_data[slot], s.frame);
        }
        if (moment && s.watch_data[slot] != nullptr) {
            SavePicture(s, MomentPictureName(s, s.frame), true, s.watch_data[slot], s.frame != s.moment_first);
        }
        if (ring && s.watch_data[slot] != nullptr) {
            RingKeep(s, s.watch_data[slot], s.frame);
        }
        s.watch_due = false;
    } else {
        s.moment_due = moment;
        s.ring_due = ring && s.watch_data[slot] != nullptr;
    }
    if (s.watch_due && s.watch_data[slot ^ 1] != nullptr) { // the frame before this one has run
        LogWatch(s.watch_data[slot ^ 1], s.frame - 1);
    }
    s.watch_due = watch && !s.flying.empty();
    // What is on its way now is this frame: the next frame's end waits for it.
    s.prev_flying = s.flying.size();
    s.prev_late_flags = s.late_flags.size();
    s.prev_late_copied = s.late_copied.size();
    s.prev_sent_count = s.sent_count;
    // The next frame takes its room from the other halves, which the frame before this one used:
    // nothing reads them any more.
    s.half ^= 1;
    s.stage_used = StageBase(s);
    s.quad_index_used = QuadIndexBase(s);
    s.quad_args_used = QuadArgsBase(s);
    s.quad_scratch_indices_used = QuadScratchBase(s);
    ++s.frames_ahead;
}

// The card's memory as Windows sees it for this program (VK_EXT_memory_budget), over the card's own
// heaps: what it lets the port use now (less when other programs take more) and what the port uses.
// False without the extension.
bool CardMemory(const Graphics& g, u64* budget, u64* usage) {
    *budget = *usage = 0;
    if (!g.memory_budget) {
        return false;
    }
    VkPhysicalDeviceMemoryBudgetPropertiesEXT heaps{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_BUDGET_PROPERTIES_EXT};
    VkPhysicalDeviceMemoryProperties2 properties{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PROPERTIES_2};
    properties.pNext = &heaps;
    Vk::vkGetPhysicalDeviceMemoryProperties2(g.physical, &properties);
    for (u32 i = 0; i < properties.memoryProperties.memoryHeapCount; ++i) {
        if ((properties.memoryProperties.memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) != 0) {
            *budget += heaps.heapBudget[i];
            *usage += heaps.heapUsage[i];
        }
    }
    return *budget != 0;
}

// Twice a second the texture allowance follows the card: the textures may hold what Windows lets the
// port use, less everything else it uses (the copy of the game's memory, the pictures drawn into, the
// driver's own, DLSS, frame generation) and a headroom for spikes and other programs. Owner, 05/12/2026:
// frame generation stopped after a cut-scene on his 8 GB card, Streamline saying the card's budget
// was used up, while the textures could grow to a fixed 2 GiB whatever the card had left
// (gpu_texture_budget_mb=2048: as before).
void FollowCardMemory(State& s) {
    const ULONGLONG now = GetTickCount64();
    if (now - s.card_memory_looked < 500) {
        return;
    }
    s.card_memory_looked = now;
    const Config::Settings& config = Config::Get();
    // The reserve back to full: only when the card shows room (Windows could grant it over the budget
    // by paging, the stutter this avoids), on another thread (an allocation takes 5-20 ms), and not
    // for 30 s after a failed try (the Julgador's review of 28bef8e).
    if (s.sparse_topping.valid() &&
        s.sparse_topping.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
        const VkDeviceMemory piece = s.sparse_topping.get();
        if (piece != VK_NULL_HANDLE) {
            s.sparse_reserve.push_back(piece);
        } else {
            s.sparse_topup_failed = now;
        }
    }
    if (s.sparse && !s.sparse_topping.valid() && s.sparse_reserve.size() < Config::Get().gpu_mirror_sparse_reserve &&
        (s.sparse_failed_at == 0 || now - s.sparse_failed_at >= 5'000) &&
        (s.sparse_topup_failed == 0 || now - s.sparse_topup_failed >= 30'000) && s.card_budget != 0 &&
        s.card_budget > s.card_usage + 2 * kSparsePool) {
        VkMemoryAllocateInfo allocate{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        allocate.allocationSize = kSparsePool;
        allocate.memoryTypeIndex = s.sparse_type;
        const VkDevice device = s.g->device;
        try { // no exception may leave this thread (it runs the game's code)
            s.sparse_topping = std::async(std::launch::async, [device, allocate] {
                VkDeviceMemory piece = VK_NULL_HANDLE;
                return Vk::vkAllocateMemory(device, &allocate, nullptr, &piece) == VK_SUCCESS ? piece : VK_NULL_HANDLE;
            });
        } catch (...) {
            s.sparse_topping = {};
        }
    }
    if (s.sparse && s.sparse_owed != 0 && (s.sparse_failed_at == 0 || now - s.sparse_failed_at >= 5'000)) {
        // gpu_mirror_sparse: blocks where a write found no memory get it now, filled from the game's
        // pages (which hold what was written), in runs.
        for (u64 b = 0; b < s.resident.size() && s.sparse_owed != 0;) {
            if (s.resident[b] != 2) {
                ++b;
                continue;
            }
            u64 end = b;
            while (end < s.resident.size() && s.resident[end] == 2) {
                ++end;
            }
            MakeResident(s, b * s.sparse_block, (end - b) * s.sparse_block);
            if (s.sparse_failed_at != 0 && GetTickCount64() - s.sparse_failed_at < 5'000) {
                break; // ran out again: next time
            }
            b = end;
        }
    }
    if (config.gpu_texture_budget_mb != 0) {
        s.textures.SetBudget(static_cast<u64>(config.gpu_texture_budget_mb) << 20);
    }
    u64 budget = 0, usage = 0;
    if (!CardMemory(*s.g, &budget, &usage)) {
        return; // no budget to follow: the fixed allowance stays
    }
    if (config.gpu_memory_test_budget_mb != 0) {
        budget = std::min<u64>(budget, static_cast<u64>(config.gpu_memory_test_budget_mb) << 20);
    }
    s.card_budget = budget;
    s.card_usage = usage;
    if (config.gpu_texture_budget_mb != 0) {
        return;
    }
    // What DLSS and frame generation hold is already in the use Windows reports (counting it again
    // left the textures 0.6 GiB in the first city run of 05/12/2026, and they were let go 913 times).
    const u64 headroom = static_cast<u64>(config.gpu_memory_headroom_mb != 0 ? config.gpu_memory_headroom_mb : 512u)
                         << 20;
    const u64 textures = Textures::CardBytes();
    const u64 others = usage > textures ? usage - textures : 0;
    constexpr u64 kLeast = 256ull << 20; // what the textures keep however full the card is
    const u64 allowance = budget > others + headroom + kLeast ? budget - others - headroom : kLeast;
    const u64 before = s.textures.Budget();
    s.textures.SetBudget(allowance);
    const u64 change = allowance > before ? allowance - before : before - allowance;
    static bool told = false;
    if (!told || change >= (256ull << 20)) {
        told = true;
        LOG_INFO(kLog, "card memory: Windows lets the port use %llu MiB and it uses %llu MiB (textures hold %llu MiB "
                       "of it); the textures may keep %llu MiB (%llu MiB kept free)",
                 budget >> 20, usage >> 20, textures >> 20, allowance >> 20, headroom >> 20);
    }
}

void Present(State& s, Host::Presenter::Target* deferred_window) {
    const bool ahead = FrameAhead(s);
    if (!ahead) {
        Flush(s, 6);
    }
    TakeScanned(s);
    HoldForPrograms(s);
    s.hide_frame = HoldForDraws(s);
    if (s.traced_written != 0) { // gpu_trace_dispatch: what the program wrote, once it is back in the game's pages
        const float* values = reinterpret_cast<const float*>(s.traced_written);
        std::string text, bits;
        for (u32 i = 0; i < 32; ++i) {
            char part[24];
            std::snprintf(part, sizeof(part), " %g", values[i]);
            text += part;
            std::snprintf(part, sizeof(part), " %08x", std::bit_cast<u32>(values[i]));
            bits += part;
        }
        LOG_INFO(kLog, "trace dispatch: the first words it wrote at %#llx:%s", s.traced_written, text.c_str());
        LOG_INFO(kLog, "trace dispatch: the same words as bits:%s", bits.c_str());
        s.traced_written = 0;
    }
    for (u32 n = 0; n < 2; ++n) { // gpu_watch_word: a word of the game's memory, when it changes
        const u64 address = n == 0 ? Config::Get().gpu_watch_word : Config::Get().gpu_watch_word2;
        MEMORY_BASIC_INFORMATION place{}; // anywhere in the process: the game's own data too
        if (address == 0 || (address & 3) != 0 ||
            VirtualQuery(reinterpret_cast<const void*>(address), &place, sizeof(place)) == 0 ||
            place.State != MEM_COMMIT || (place.Protect & (PAGE_NOACCESS | PAGE_GUARD)) != 0) {
            continue;
        }
        const u32 value = *reinterpret_cast<const volatile u32*>(address);
        ++s.watched_frames[n];
        s.watched_nonzero[n] += value != 0 ? 1 : 0;
        if (value != s.watched_word[n] || s.frame % 600 == 0) {
            LOG_INFO(kLog, "watch word, frame %llu: the word at %#llx is %u (%#x); other than zero in %llu of %llu "
                           "frames so far", s.frame, address, value, value, s.watched_nonzero[n], s.watched_frames[n]);
            s.watched_word[n] = value;
        }
    }
    FollowCardMemory(s);
    s.textures.NewFrame();
    if (ahead && !s.broken) {
        PresentAhead(s, deferred_window); // starts the whole memory look after the last batch
        return;
    }
    s.sync_whole_due = !EarlyWholeLook(s);
    if (s.broken) {
        return;
    }
    std::map<u64, u64> seen; // per picture, the value its last per-draw probe had
    for (size_t i = 0; i < s.probes.size(); ++i) { // gpu_probe: what the passes left at the pixel
        const State::Probe& probe = s.probes[i];
        const u8* b = s.probe_data + 16 * i;
        u64 value;
        float number;
        std::memcpy(&value, b, 8);
        std::memcpy(&number, b, 4);
        if (probe.format == VK_FORMAT_UNDEFINED) { // gpu_probe_ps: a buffer's words in the card's copy
            if (probe.y == 0) {
                std::string text;
                for (u32 w = 0; w < 64; ++w) {
                    u32 word;
                    std::memcpy(&word, b + 4 * w, 4);
                    char part[12];
                    std::snprintf(part, sizeof(part), " %08x", word);
                    text += part;
                }
                if (probe.x == 32) {
                    LOG_INFO(kLog, "probe table, frame %llu pass %u draw %u: record at %#llx; the card's copy had%s",
                             s.frame, probe.pass, probe.draw, probe.address, text.substr(0, 9 * 32).c_str());
                } else {
                    LOG_INFO(kLog, "probe memory, frame %llu pass %u draw %u: %s register %u names the buffer at "
                                   "%#llx; the card's copy had%s",
                             s.frame, probe.pass, probe.draw, probe.x < 16 ? "pixel" : "vertex", probe.x & 15,
                             probe.address, text.c_str());
                }
            }
            continue;
        }
        if (probe.draw != 0) { // after a draw: only the draws that changed the pixel are worth a line
            const auto last = seen.find(probe.address);
            const bool same = last != seen.end() && last->second == value;
            seen[probe.address] = value;
            if (same) {
                continue;
            }
        }
        char draw[32] = "";
        if (probe.draw != 0) {
            std::snprintf(draw, sizeof(draw), " after draw %u", probe.draw);
        }
        LOG_INFO(kLog, "probe %3u%s: %#llx (format %d, order %u) at %u,%u: bytes %02x %02x %02x %02x %02x %02x "
                       "%02x %02x, as a float %g (frame %llu)",
                 probe.pass, draw, probe.address, static_cast<int>(probe.format), probe.swap, probe.x, probe.y,
                 b[0], b[1], b[2], b[3], b[4], b[5], b[6], b[7], number, s.frame);
    }
    s.probes.clear();
    for (const State::ProbeLater& later : s.probe_later) {
        const u32* d = reinterpret_cast<const u32*>(later.address);
        std::string text;
        for (u32 i = 0; i < 32; ++i) {
            char part[12];
            std::snprintf(part, sizeof(part), " %08x", d[i]);
            text += part;
        }
        LOG_INFO(kLog, "probe table, frame %llu pass %u draw %u: record at %#llx; at the frame's end the game's "
                       "memory has%s", s.frame, later.pass, later.draw, later.address, text.c_str());
    }
    s.probe_later.clear();
    if (s.depth_copy_pass != 0) { // the depth picture of a pass, as grey: black is 0, white the largest value
        const size_t count = static_cast<size_t>(s.depth_copy_width) * s.depth_copy_height;
        float largest = 0.0f;
        for (size_t i = 0; i < count; ++i) {
            largest = s.depth_copy_data[i] > largest ? s.depth_copy_data[i] : largest;
        }
        std::vector<u32> pixels(count);
        for (size_t i = 0; i < count; ++i) {
            const u32 grey = largest > 0.0f ? static_cast<u32>(s.depth_copy_data[i] / largest * 255.0f) : 0;
            pixels[i] = 0xFF000000u | (grey << 16) | (grey << 8) | grey;
        }
        wchar_t name[64];
        std::swprintf(name, std::size(name), L"\\local\\captures\\gpu-depth-%u.png", s.depth_copy_pass);
        if (Png::Write(Config::Get().root_dir + name, pixels.data(), s.depth_copy_width, s.depth_copy_height)) {
            LOG_INFO(kLog, "depth picture of pass %u saved as local\\captures\\gpu-depth-%u.png (%ux%u, white = %g)",
                     s.depth_copy_pass, s.depth_copy_pass, s.depth_copy_width, s.depth_copy_height, largest);
        }
        s.depth_copy_pass = 0;
    }
    const u64 chosen = Chosen(s, Config::Get().gpu_save);
    const bool first_of_burst = chosen != 0 && s.frame == chosen;
    const bool by_number = chosen != 0 && s.frame >= chosen && s.frame - chosen < Config::Get().gpu_save_burst;
    // gpu_save_every: the first frame shown in each stretch of that many seconds.
    const u32 seconds = static_cast<u32>(Log::Milliseconds() / 1000);
    const bool by_time = Config::Get().gpu_save_every != 0 && seconds >= s.next_timed_save;
    if (by_time) {
        s.next_timed_save = seconds - seconds % Config::Get().gpu_save_every + Config::Get().gpu_save_every;
    }
    // gpu_watch_*: a part of the picture read back every frame (through the same 8-bit copy).
    const Config::Settings& settings = Config::Get();
    const bool watch = settings.gpu_watch_w != 0 && settings.gpu_watch_h != 0 &&
                       settings.gpu_watch_x + settings.gpu_watch_w <= kWidth &&
                       settings.gpu_watch_y + settings.gpu_watch_h <= kHeight;
    const bool by_moment = MomentPicture(s); // F8: this frame's picture is kept
    if (s.moment_before_due) { // the path that waits for the frame: no ring is fed here, what there is goes out
        s.moment_before_due = false;
        s.ring_due = false;
        MomentBefore(s);
    }
    if (s.moment_due) { // the frame before this one went ahead (PresentAhead) and has run by now (Flush above)
        const u32 before = static_cast<u32>((s.frame - 1) & 1);
        if (s.watch_data[before] != nullptr) {
            SavePicture(s, MomentPictureName(s, s.frame - 1), true, s.watch_data[before], s.frame - 1 != s.moment_first);
        }
        s.moment_due = false;
    }
    const bool save = by_number || by_time || watch || by_moment;
    if (save && s.readback == VK_NULL_HANDLE) {
        void* data = nullptr;
        if (CreateHostBuffer(s, 4ull * kWidth * kHeight, VK_BUFFER_USAGE_TRANSFER_DST_BIT, &s.readback,
                             &data, true)) {
            s.readback_data = static_cast<const u8*>(data);
        }
    }
    Host::Presenter::Target window;
    const bool show = !s.hide_frame && Host::Presenter::AcquireTarget(s.frame, &window, FrameGenerationIdle(s));
    if (!show && !save) {
        return;
    }
    VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    Vk::vkResetCommandBuffer(s.side, 0);
    Vk::vkBeginCommandBuffer(s.side, &begin);
    // The picture a setting asks for, else the one the frame drew last: the game's final picture.
    Target* picture = s.snapshot_frame == s.frame ? s.snapshot.get()
                      : s.shown != nullptr        ? s.shown
                                                  : s.last_colour;
    if (picture == nullptr || picture->depth) { // nothing drawn in this frame: a dark picture
        picture = &s.blank;
        s.blank.fresh = false; // its clear is this one (ClearFresh would clear it again, to black)
        MoveTo(s.side, s.blank, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, false);
        const VkClearColorValue dark{{0.10f, 0.11f, 0.14f, 1.0f}};
        const VkImageSubresourceRange whole{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        Vk::vkCmdClearColorImage(s.side, s.blank.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &dark, 1,
                                 &whole);
    }
    const bool readback = save && s.readback != VK_NULL_HANDLE;
    // gpu_save_window uses the window's size in the top left corner of the capture image.
    const bool as_window = show && Config::Get().gpu_save_window && window.extent.width <= kWidth &&
                           window.extent.height <= kHeight;
    const VkExtent2D capture_extent = as_window ? window.extent : VkExtent2D{kWidth, kHeight};
    if (show || readback) {
        BlitPresentedFrame(s, s.side, *picture, show ? &window : nullptr, readback ? capture_extent : VkExtent2D{});
    }
    if (readback) {
        VkBufferImageCopy region{};
        region.imageSubresource = VkImageSubresourceLayers{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        region.imageExtent = VkExtent3D{kWidth, kHeight, 1};
        Vk::vkCmdCopyImageToBuffer(s.side, s.capture_picture.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                                   s.readback, 1, &region);
    }
    Vk::vkEndCommandBuffer(s.side);
    bool presented = false;
    {
        WaitSite site(s, 2);
        presented = SubmitAndWait(s, s.side, show ? &window : nullptr);
    }
    if (!presented) {
        return;
    }
    if (show) {
        DrainSender(s); // the batch with the picture was sent and waited for (SubmitAndWait drained before it)
        if (!s.broken) {
            if (deferred_window != nullptr) {
                *deferred_window = window;
            } else {
                Host::Presenter::PresentTarget(window);
            }
        }
    }
    if (watch && s.readback_data != nullptr) {
        LogWatch(s.readback_data, s.frame);
    }
    if (by_number && s.readback != VK_NULL_HANDLE) {
        SavePicture(s, std::to_wstring(s.frame));
    }
    if (by_moment && s.readback != VK_NULL_HANDLE) {
        SavePicture(s, MomentPictureName(s, s.frame), true, nullptr, s.frame != s.moment_first);
    }
    if (by_time && s.readback != VK_NULL_HANDLE) {
        wchar_t name[32];
        std::swprintf(name, std::size(name), L"t%03u", seconds);
        SavePicture(s, name);
    }
    if (first_of_burst && s.readback != VK_NULL_HANDLE && Config::Get().gpu_save_all) {
        // Every colour picture of some size this frame drew into, as it is at the frame's end.
        for (Target& target : s.targets) {
            // gpu_save_picture=<hex address>: that picture too, drawn in this frame or not (what a
            // texture still reads long after the game stopped drawing it).
            const bool asked = Config::Get().gpu_save_picture != 0 && target.address == Config::Get().gpu_save_picture;
            if (target.depth || ((target.width < 240 || target.written_in_frame != s.frame) && !asked)) {
                continue;
            }
            Vk::vkResetCommandBuffer(s.side, 0);
            Vk::vkBeginCommandBuffer(s.side, &begin);
            ClearFresh(s.side, target);
            MoveTo(s.side, target, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
            MoveTo(s.side, s.capture_picture, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, false);
            Blit(s.side, target.image, VkExtent2D{target.width, target.height}, s.capture_picture.image,
                 VkExtent2D{kWidth, kHeight});
            MoveTo(s.side, s.capture_picture, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
            VkBufferImageCopy region{};
            region.imageSubresource = VkImageSubresourceLayers{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            region.imageExtent = VkExtent3D{kWidth, kHeight, 1};
            Vk::vkCmdCopyImageToBuffer(s.side, s.capture_picture.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                                       s.readback, 1, &region);
            // A 16-bit float picture also as it is: 8 bytes a pixel, rows from the top, layer 0.
            const bool raw = target.format == VK_FORMAT_R16G16B16A16_SFLOAT && target.width <= kWidth &&
                             target.height <= kHeight;
            if (raw && s.raw_readback == VK_NULL_HANDLE) {
                void* data = nullptr;
                if (CreateHostBuffer(s, 8ull * kWidth * kHeight, VK_BUFFER_USAGE_TRANSFER_DST_BIT, &s.raw_readback,
                                     &data, true)) {
                    s.raw_readback_data = static_cast<const u8*>(data);
                }
            }
            if (raw && s.raw_readback != VK_NULL_HANDLE) {
                VkBufferImageCopy whole{};
                whole.imageSubresource = VkImageSubresourceLayers{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
                whole.imageExtent = VkExtent3D{target.width, target.height, 1};
                Vk::vkCmdCopyImageToBuffer(s.side, target.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, s.raw_readback,
                                           1, &whole);
            }
            Vk::vkEndCommandBuffer(s.side);
            if (!SubmitAndWait(s, s.side, nullptr)) {
                return;
            }
            wchar_t name[96];
            std::swprintf(name, std::size(name), L"%llu-%llx-%ux%u-f%d", s.frame, target.address, target.width,
                          target.height, static_cast<int>(target.format));
            SavePicture(s, name);
            if (raw && s.raw_readback_data != nullptr) {
                const std::wstring path = Config::Get().root_dir + L"\\local\\captures\\gpu-" + name + L".bin";
                const HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                                                FILE_ATTRIBUTE_NORMAL, nullptr);
                if (file != INVALID_HANDLE_VALUE) {
                    DWORD written = 0;
                    WriteFile(file, s.raw_readback_data, static_cast<DWORD>(8ull * target.width * target.height),
                              &written, nullptr);
                    CloseHandle(file);
                }
            }
        }
    }
    // gpu_save_motion (tests): in each saved frame, the motion picture (two 16-bit floats a pixel:
    // the vectors DLSS reads; an 8-bit picture of it reads 0) as it is, rows from the top:
    // local\captures\gpu-<frame>-motion-<address>-<w>x<h>.bin (owner, 28/11/2026: the clothes that
    // flicker with DLSS).
    if ((by_number || by_moment) && Config::Get().gpu_save_motion) { // a saved frame, or one of an F8 mark's
        u32 motion_targets = 0, motion_saved = 0;
        for (Target& target : s.targets) {
            if (target.depth || target.format != VK_FORMAT_R16G16_SFLOAT || target.width > kWidth ||
                target.height > kHeight) {
                continue;
            }
            ++motion_targets;
            if (target.written_in_frame + 1 < s.frame) { // drawn this frame (or the last, when saved at its end)
                continue;
            }
            ++motion_saved;
            if (s.raw_readback == VK_NULL_HANDLE) {
                void* data = nullptr;
                if (CreateHostBuffer(s, 8ull * kWidth * kHeight, VK_BUFFER_USAGE_TRANSFER_DST_BIT, &s.raw_readback,
                                     &data, true)) {
                    s.raw_readback_data = static_cast<const u8*>(data);
                }
            }
            if (s.raw_readback == VK_NULL_HANDLE || s.raw_readback_data == nullptr) {
                break;
            }
            Vk::vkResetCommandBuffer(s.side, 0);
            Vk::vkBeginCommandBuffer(s.side, &begin);
            MoveTo(s.side, target, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
            VkBufferImageCopy whole{};
            whole.imageSubresource = VkImageSubresourceLayers{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            whole.imageExtent = VkExtent3D{target.width, target.height, 1};
            Vk::vkCmdCopyImageToBuffer(s.side, target.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, s.raw_readback, 1,
                                       &whole);
            Vk::vkEndCommandBuffer(s.side);
            if (!SubmitAndWait(s, s.side, nullptr)) {
                return;
            }
            wchar_t name[96];
            std::swprintf(name, std::size(name), L"%llu-motion-%llx-%ux%u", s.frame, target.address, target.width,
                          target.height);
            const std::wstring path = Config::Get().root_dir + L"\\local\\captures\\gpu-" + name + L".bin";
            const HANDLE file =
                CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
            if (file != INVALID_HANDLE_VALUE) {
                DWORD written = 0;
                WriteFile(file, s.raw_readback_data, static_cast<DWORD>(4ull * target.width * target.height), &written,
                          nullptr);
                CloseHandle(file);
            }
        }
        LOG_INFO(kLog, "frame %llu: %u motion pictures, %u of them drawn lately and saved raw", s.frame, motion_targets,
                 motion_saved);
    }
    // button_icons_find_all: a press of F9 also saves, once each, every colour picture the port holds
    // that this frame did not draw into: pictures the game copied in by the card, such as the
    // interface's sheets with the prompt pictures, which the texture search never sees (they are
    // pictures, not textures). As local\captures\gpu-find-<address>-<w>x<h>-f<format>.png, stretched.
    // F10: the pictures (slow in a menu, where nothing of the scene is drawn again); F9: only the
    // frame's signature below (quick).
    static bool f9_before = false, f10_before = false;
    const bool finding = Config::Get().button_icons_find && Config::Get().button_icons_find_all;
    const bool f9 = finding && (GetAsyncKeyState(VK_F9) & 0x8000) != 0;
    const bool f10 = finding && (GetAsyncKeyState(VK_F10) & 0x8000) != 0;
    const bool f9_pressed = f9 && !f9_before, f10_pressed = f10 && !f10_before;
    f9_before = f9;
    f10_before = f10;
    if (f10_pressed) {
        if (s.readback == VK_NULL_HANDLE) {
            void* data = nullptr;
            if (CreateHostBuffer(s, 4ull * kWidth * kHeight, VK_BUFFER_USAGE_TRANSFER_DST_BIT, &s.readback, &data,
                                 true)) {
                s.readback_data = static_cast<const u8*>(data);
            }
        }
        static std::unordered_set<u64> found_saved;
        u32 found = 0;
        for (Target& target : s.targets) {
            if (s.readback == VK_NULL_HANDLE || target.depth || target.width < 32 || target.height < 32 ||
                target.written_in_frame == s.frame || !found_saved.insert(target.address).second) {
                continue;
            }
            Vk::vkResetCommandBuffer(s.side, 0);
            Vk::vkBeginCommandBuffer(s.side, &begin);
            ClearFresh(s.side, target);
            MoveTo(s.side, target, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
            MoveTo(s.side, s.capture_picture, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, false);
            Blit(s.side, target.image, VkExtent2D{target.width, target.height}, s.capture_picture.image,
                 VkExtent2D{kWidth, kHeight});
            MoveTo(s.side, s.capture_picture, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
            VkBufferImageCopy region{};
            region.imageSubresource = VkImageSubresourceLayers{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            region.imageExtent = VkExtent3D{kWidth, kHeight, 1};
            Vk::vkCmdCopyImageToBuffer(s.side, s.capture_picture.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                                       s.readback, 1, &region);
            Vk::vkEndCommandBuffer(s.side);
            if (!SubmitAndWait(s, s.side, nullptr)) {
                return;
            }
            wchar_t name[96];
            std::swprintf(name, std::size(name), L"find-%llx-%ux%u-f%d", target.address, target.width, target.height,
                          static_cast<int>(target.format));
            SavePicture(s, name);
            ++found;
        }
        LOG_INFO(kLog, "button icons: F10, %u pictures this frame did not draw into saved (gpu-find-*)", found);
    }
    if (f9_pressed) {
        std::vector<std::pair<u64, u64>> pairs = s.frame_signature;
        std::sort(pairs.begin(), pairs.end());
        pairs.erase(std::unique(pairs.begin(), pairs.end()), pairs.end());
        wchar_t file_name[96];
        std::swprintf(file_name, std::size(file_name), L"\\local\\captures\\frame-sig-%llu.txt", s.frame);
        if (FILE* file = _wfopen((Config::Get().root_dir + file_name).c_str(), L"w"); file != nullptr) {
            for (const auto& [program, texture] : pairs) {
                std::fprintf(file, "%llx %llx\n", static_cast<unsigned long long>(program),
                             static_cast<unsigned long long>(texture));
            }
            std::fclose(file);
        }
        LOG_INFO(kLog, "button icons: F9, frame %llu drew with %zu (pixel program, texture) pairs: frame-sig-%llu.txt",
                 s.frame, pairs.size(), s.frame);
    }
    s.frame_signature.clear();
}

void LogReport() {
    State& s = GetState();
    if (!s.enabled) {
        return;
    }
    if (Config::Get().gpu_ask_once == 2) {
        const auto& asks = s.ask_once;
        LOG_INFO(kLog, "gpu_ask_once audit total: %llu original questions, %llu candidate questions, "
                       "%llu pages spanned only by original questions, %llu written pages in omitted spans, "
                       "%llu failed questions",
                 asks.baseline_questions, asks.kept_questions, asks.omitted_pages, asks.found, asks.failed_takes);
    }
    const auto late_report = [](const char* option, const LateFlagLook::Audit& audit) {
        LOG_INFO(kLog, "%s audit total: %llu eligible flag ranges, %llu written pages peeked, "
                       "%llu written pages only covered by the original mandatory questions, "
                       "%llu failed peeks, %llu failed questions, %llu failed timeline reads",
                 option, audit.eligible, audit.found, audit.omitted_found, audit.failed_peeks, audit.failed_takes,
                 audit.failed_counters);
    };
    if (Config::Get().gpu_late_done == 2) {
        late_report("gpu_late_done", s.late_flag_look.done);
    } else if (s.late_flag_look.done.failed_counters != 0) {
        LOG_WARN(kLog, "gpu_late_done: %llu timeline reads failed; flag ranges were retained on those looks",
                 s.late_flag_look.done.failed_counters);
    }
    if (Config::Get().gpu_late_memo == 2) {
        late_report("gpu_late_memo", s.late_flag_look.memo);
    }
    LOG_INFO(kLog, "window: %llu frames were not shown because the monitor had no image free "
                   "(longest run: %llu frames)",
             Host::Presenter::TargetsSkipped(), Host::Presenter::LongestTargetSkip());
    LOG_INFO(kLog, "GPU view: %llu frames, %llu draws by the card (%.0f a frame); translated: %u "
                   "vertex and %u pixel programs (not: %u and %u; %u vertex and %u pixel ones kept by earlier runs); %u "
                   "pipelines made on demand (%u draw lookups reused a ready pipeline), %u refused; %zu pictures "
                   "drawn into, %llu MiB of card memory",
             s.total_frames, s.total_draws,
             s.total_frames != 0 ? static_cast<double>(s.total_draws) / s.total_frames : 0.0,
             s.vertex_translated, s.pixel_translated, s.vertex_failed, s.pixel_failed, s.vertex_from_records,
             s.pixel_from_records,
             s.made.load(), s.shared_ready.load(), s.refused.load(), s.targets.size(), s.target_bytes >> 20);
    {
        u64 lost = s.waiting_lost; // and what the last frames left open
        for (const Target& target : s.targets) {
            if (target.left_out_then != 0 && target.asked_in_frame + 1 < s.frame) {
                lost += target.left_out_then;
            }
        }
        LOG_INFO(kLog, "draws left out while their pipeline was made: %llu in %u frames, the last in frame %llu; "
                       "%llu of them into a picture the game did not draw into again in the next frame; "
                       "%u frames with many left out were not shown, and the game was held %u time(s) for them, "
                       "%.2f s in all",
                 s.waiting_draws, s.waiting_frames, s.last_waiting_frame, lost, s.frames_hidden, s.draw_holds,
                 s.draw_hold_ms / 1000.0);
    }
    LOG_INFO(kLog, "frames whose end did not wait for the card (only for the frame before): %llu of %llu",
             s.frames_ahead, s.total_frames);
    LOG_INFO(kLog, "compute: %llu dispatches run; %u programs translated, %u not; %.0f ms of the game's "
                   "thread spent making their pipelines",
             s.total_dispatches, s.compute_translated, s.compute_failed, s.compute_create_ms);
    LOG_INFO(kLog, "cache of compute programs: %u kept by earlier runs, %u prepared (%u could not be), %.0f ms of "
                   "the helpers' time; %u taken by the game (%u still being made by a helper), %u copies of "
                   "programs made before; %u new ones kept",
             s.prepared_listed, s.prepared_made.load(), s.prepared_failed.load(),
             static_cast<double>(s.prepare_microseconds.load()) / 1000.0, s.prepared_used, s.prepared_waited,
             s.copies_used, s.records_kept);
    LOG_INFO(kLog, "compute programs seen ahead in command buffers: %u new ones sent to the helpers, %u of them "
                   "taken by the game; looking ahead took %.0f ms (%.3f ms a frame)",
             s.foreseen_queued, s.foreseen_used, s.foresee_ms,
             s.total_frames != 0 ? s.foresee_ms / static_cast<double>(s.total_frames) : 0.0);
    LOG_INFO(kLog, "compute programs made before their first use: %u records found in the game's memory, %u "
                   "programs sent to the helpers (the cache's too), %u of the memory's taken by the game; %llu MiB "
                   "looked through in %.0f ms on the scanner's thread (%llu times all of the game's own memory); "
                   "handing them over took %.0f ms of the game's thread; the game was held %u time(s) for them, "
                   "%.1f s in all",
             s.scan_records, s.scan_queued, s.scan_used, s.scan_bytes.load() >> 20,
             static_cast<double>(s.scan_microseconds.load()) / 1000.0, s.scan_passes.load(), s.scan_take_ms, s.holds,
             s.hold_ms / 1000.0);
    LOG_INFO(kLog, "occlusion: %llu queries of the game, %llu draws counted, %llu results seen visible, "
                   "%zu different queries, %llu counts lost",
             s.occlusion_queries, s.occlusion_draws, s.occlusion_visible, s.occlusion_count.size(),
             s.occlusion_lost);
    LOG_INFO(kLog, "making the programs took %.0f ms of translation on the game's thread and %.0f ms on the "
                   "helpers, and %.0f ms of the graphics driver's time, spread over %u helper threads",
             s.translate_ms, static_cast<double>(s.translate_microseconds.load()) / 1000.0,
             static_cast<double>(s.driver_microseconds.load()) / 1000.0, s.helpers);
    if (Config::Get().translator_check) {
        LOG_INFO(kLog, "translator check: %u programs compared with the interpreter over %llu "
                       "vertices: %u agree, %u differ; %u times the inputs on the card differed, %u programs "
                       "never compared, %u still waiting for another try; "
                       "largest difference %.2g of the position's size",
                 s.checked, s.checked_vertices, s.agreed, s.checked - s.agreed, s.vertex_inputs_differed,
                 s.vertex_never_compared, s.vertex_check_pending, s.worst);
    }
    if (s.check_buffer != VK_NULL_HANDLE) {
        const State::ComputeCheckTotals& c = s.compute_check;
        LOG_INFO(kLog, "compute check: %u programs compared over %llu threads and %llu words written: %u agree, "
                       "%u differ (%u only in values that depend on rounding), %u had different inputs on the card, "
                       "%u inconclusive; %u lost writes in the copy back, %u wrote outside what goes back to the "
                       "game; largest float difference %.2g; %.0f ms in all",
                 c.checked, static_cast<unsigned long long>(c.threads), static_cast<unsigned long long>(c.words),
                 c.agreed, c.differed, c.differed_rounding, c.inputs_differed, c.inconclusive, c.copy_back_lost,
                 c.outside_copy_back, c.worst, c.ms);
        LOG_INFO(kLog, "compute check coverage: %u programs run in the interpreter, %u lack an instruction (%s); "
                       "left out: %u write no memory, %u write a buffer whose place is not known, %u read textures, "
                       "%u run in lockstep; the probes took %.0f ms",
                 c.runnable, c.unsupported, MissingInstructions(s).c_str(), c.left_no_writes, c.left_unknown_place,
                 c.left_textures, c.left_lockstep, c.probe_ms);
    }
    s.textures.LogReport();
}
const int g_report = (Runtime::AddShutdownReport(&LogReport), 0);

// When the pictures stop (Runtime::WatchProgress): whether the card still has work it was sent
// (asked with a zero wait on the mark of the last batch sent ahead) and what is held for it. Read
// beside the game's threads: counts only.
void LogStall() {
    State& s = GetState();
    if (!s.enabled) {
        return;
    }
    const char* card = "no marks";
    if (s.timeline != VK_NULL_HANDLE && s.timeline_sent != 0) {
        const u64 mark = s.timeline_sent;
        VkSemaphoreWaitInfo wait{VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO};
        wait.semaphoreCount = 1;
        wait.pSemaphores = &s.timeline;
        wait.pValues = &mark;
        const VkResult reached = Vk::vkWaitSemaphores(s.g->device, &wait, 0);
        card = reached == VK_SUCCESS ? "the card has run everything sent"
               : reached == VK_TIMEOUT ? "the card has NOT run everything sent"
                                       : "the card's mark could not be read";
    }
    LOG_WARN(kLog, "stall: frame %llu; %llu batches sent ahead, %llu known done, %zu on their way; %s (mark %llu); "
                   "batches writing memory still out: %s (%zu flag ranges, %zu card copies); recording: %s, %u draws; "
                   "broken: %s",
             s.frame, s.sent_count, s.done_count, s.flying.size(), card, s.timeline_sent, s.late_writes ? "yes" : "no",
             s.late_flags.size(), s.late_copied.size(), s.recording ? "yes" : "no", s.recorded_draws,
             s.broken ? "yes" : "no");
    // The first batch on its way the card has not finished, and what is in it.
    for (size_t i = 0; i < s.flying.size(); ++i) {
        const State::Batch& batch = s.batches[s.flying[i]];
        if (SendOnHelper() && GetSender().sent != GetSender().posted) {
            break; // the batch sender may hold these fences in vkQueueSubmit: not looked at
        }
        if (Vk::vkGetFenceStatus(s.g->device, batch.fence) != VK_NOT_READY) {
            continue;
        }
        LOG_WARN(kLog, "stall: the first unfinished batch (%zu of %zu on their way) holds %zu draws and dispatches; "
                       "its compute programs:", i + 1, s.flying.size(), batch.what.size());
        u32 shown = 0;
        for (const auto& [vertex, program, extra] : batch.what) {
            if (vertex != 0 || shown >= 48) {
                continue; // draws are listed apart below
            }
            ++shown;
            if ((extra >> 63) != 0) {
                const u64 at = extra & ~(1ull << 63);
                u32 counts[3] = {};
                if (Kernel::Memory::Readable(at, 12)) {
                    std::memcpy(counts, reinterpret_cast<const void*>(at), 12);
                }
                LOG_WARN(kLog, "stall:   %#llx, indirect: counts at %#llx are now %u x %u x %u", program, at, counts[0],
                         counts[1], counts[2]);
            } else {
                LOG_WARN(kLog, "stall:   %#llx over %llu x %llu x %llu groups", program, extra & 0xFFFFF,
                         (extra >> 20) & 0xFFFFF, (extra >> 40) & 0xFFFFF);
            }
        }
        u32 draws = 0;
        for (const auto& [vertex, program, target] : batch.what) {
            if (vertex != 0 && draws++ < 12) {
                LOG_WARN(kLog, "stall:   draw: vertex %#llx, pixel %#llx, into %#llx", vertex, program, target);
            }
        }
        break;
    }
}
const int g_stall = (Runtime::AddStallReport(&LogStall), 0);

} // namespace

void KeepPackPrograms() { (void)KeepPackProgramsNow(); }

void CheckPackPrograms() { CheckPackProgramsNow(); }

bool Enabled() {
    static const bool configured = [] {
        State& s = GetState();
        Gcn::SetStructuredFlow(Config::Get().gpu_structured_flow);
        Gcn::SetSalt(Config::Get().gpu_spirv_salt);
        s.enabled = Config::Get().gpu_view && Init(s);
        return s.enabled;
    }();
    return configured;
}

// gpu_piece_draws: a batch that has grown that long is sent to the card at once, so that the
// card starts on a long pass while the rest of it is still being recorded (instead of waiting
// for the next point where the game could see a write). Not for a batch that has to be waited
// for anyway (quads).
void SendPiece(State& s) {
    const u32 piece = Config::Get().gpu_piece_draws;
    if (piece != 0 && s.recording && !s.broken && !s.batch_must_finish && s.recorded_draws >= piece) {
        Flush(s, 7);
    }
}

// Packets with which the game asks the GPU to finish earlier work or to make its writes seen
// (cache flushes and partial flushes, waits for a memory word).
void NoteSync(State& s, u32 op) {
    if (op == Pm4::kOpEventWrite || op == Pm4::kOpAcquireMem || op == Pm4::kOpWaitRegMem ||
        op == Pm4::kOpMemSemaphore) {
        s.sync_asked = true;
    }
}

// The words of WAIT_REG_MEM packets that were not met when the walker reached them (IsWaitedWord).
std::array<std::atomic<u64>, 64> g_waited_words{};

void NoteWaitedWord(u64 address) {
    for (std::atomic<u64>& slot : g_waited_words) {
        u64 seen = slot.load(std::memory_order_relaxed);
        if (seen == address) {
            return;
        }
        if (seen == 0 && slot.compare_exchange_strong(seen, address, std::memory_order_relaxed)) {
            return;
        }
        if (seen == address) {
            return;
        }
    }
}

bool IsWaitedWord(u64 address) {
    for (const std::atomic<u64>& slot : g_waited_words) {
        const u64 word = slot.load(std::memory_order_relaxed);
        if (word == 0) {
            return false;
        }
        if (word == (address & ~3ull)) {
            return true;
        }
    }
    return false;
}

// gpu_queue_census: a label a stream writes, or a memory word it polls (the game's own order between
// the drawing and the compute rings: on the PS4 the rings run beside the drawing, ordered only by such
// waits).
void CensusLabels(State& s, bool ring, u32 op, const u32* body, u32 body_words) {
    if (!s.census) {
        return;
    }
    u64 written = 0, polled = 0;
    if ((op == Pm4::kOpWriteData || op == Pm4::kOpEventWriteEop || op == Pm4::kOpEventWriteEos) && body_words >= 3) {
        written = (body[1] & ~3ull) | (static_cast<u64>(body[2] & 0xFFFF) << 32);
    } else if (op == Pm4::kOpReleaseMem && body_words >= 4) {
        written = (body[2] & ~3ull) | (static_cast<u64>(body[3] & 0xFFFF) << 32);
    } else if (op == Pm4::kOpCopyData && body_words >= 5 && (((body[0] >> 8) & 0xF) == 1 || ((body[0] >> 8) & 0xF) == 5)) {
        written = (body[3] & ~3ull) | (static_cast<u64>(body[4] & 0xFFFF) << 32);
    } else if (op == Pm4::kOpDmaData && body_words >= 5 && ((body[0] >> 20) & 3) == 0) {
        written = body[3] | (static_cast<u64>(body[4] & 0xFFFF) << 32);
    } else if (op == Pm4::kOpWaitRegMem && body_words >= 3 && (body[0] & 0x10) != 0) {
        polled = (body[1] & ~3ull) | (static_cast<u64>(body[2] & 0xFFFF) << 32);
    }
    if (written != 0) {
        (ring ? s.census_ring_labels : s.census_drawing_labels).insert(written);
    }
    if (polled != 0) {
        ++s.census_waits[ring ? 0 : 2];
        s.census_waits[ring ? 1 : 3] += (ring ? s.census_drawing_labels : s.census_ring_labels).count(polled) != 0 ? 1 : 0;
    }
}

void OnPacket(u32 header, const u32* body, u32 body_words) {
    State& s = GetState();
    const u32 op = Pm4::PacketOp(header);
    NoteSync(s, op);
    CensusLabels(s, false, op, body, body_words);
    switch (op) {
    case Pm4::kOpSetShReg:
    case Pm4::kOpSetContextReg:
    case Pm4::kOpSetUconfigReg: {
        if (body_words < 2) {
            break;
        }
        u32* space = op == Pm4::kOpSetShReg ? s.sh : op == Pm4::kOpSetContextReg ? s.ctx : s.uconfig;
        const u32 first = body[0] & 0xFFFF;
        for (u32 k = 1; k < body_words && first + k - 1 < kSpaceSize; ++k) {
            space[first + k - 1] = body[k];
        }
        break;
    }
    case Pm4::kOpWaitRegMem: {
        // [0] bits 0..2 the comparison (0 always, 1 <, 2 <=, 3 =, 4 !=, 5 >=, 6 >), bit 4 a memory
        // word (else a register); [1], [2] its address; [3] the value; [4] the mask. The game puts
        // these in its command buffers where the GPU has to wait for another of its threads (the
        // word is that thread's "ready" mark for data it writes): in the dock scene about 15 a
        // frame, nearly all not met yet when the walker reaches them.
        if (body_words < 5 || (body[0] & Pm4::kWaitMemory) == 0) {
            break;
        }
        const u64 address = ((static_cast<u64>(body[2]) << 32) | body[1]) & ~3ull;
        Kernel::Memory::Mapping mapping;
        if (!Kernel::Memory::Find(address, &mapping) || mapping.reserved_only ||
            address + 4 > mapping.address + mapping.size) {
            break;
        }
        const u32 wanted = body[3], mask = body[4], compare = body[0] & 7;
        const auto met = [&] {
            const u32 word = *reinterpret_cast<const volatile u32*>(address) & mask;
            return compare == 0   ? true
                   : compare == 1 ? word < wanted
                   : compare == 2 ? word <= wanted
                   : compare == 3 ? word == wanted
                   : compare == 4 ? word != wanted
                   : compare == 5 ? word >= wanted
                   : compare == 6 ? word > wanted
                                  : true;
        };
        ++s.waits_seen;
        // The replay (src/core/replay.cpp): a recording keeps what other threads wrote by the time
        // the wait ended and how it ended; playing it back hands those bytes over at the same point.
        LARGE_INTEGER wait_from;
        QueryPerformanceCounter(&wait_from);
        u32 wait_outcome = 0; // 0 met at once, 1 met after waiting, 2 given up, 3 not met and not waited for
        Replay::BeforeWaitTest(address, true);
        if (!met()) {
            ++s.waits_unmet;
            wait_outcome = 3;
            NoteWaitedWord(address);
            if (Config::Get().gpu_honor_waits) {
                // What was recorded before the wait runs as it is; the walker waits for the word, then
                // the hot parts of the memory are looked at again, so the draws after the wait get
                // the data the other thread wrote (without this they could get last frame's, or
                // half-written data: an object flickered for a frame or two now and then).
                Flush(s, 0, true);
                LARGE_INTEGER frequency, start, now;
                QueryPerformanceFrequency(&frequency);
                QueryPerformanceCounter(&start);
                bool timed_out = false;
                for (u32 turn = 0; !(Replay::BeforeWaitTest(address, false), met()); ++turn) {
                    QueryPerformanceCounter(&now);
                    if (now.QuadPart - start.QuadPart > frequency.QuadPart / 5) { // 200 ms: never for good
                        timed_out = true;
                        break;
                    }
                    if (turn < 64) {
                        YieldProcessor();
                    } else {
                        SwitchToThread();
                    }
                }
                QueryPerformanceCounter(&now);
                s.waits_ms += static_cast<double>(now.QuadPart - start.QuadPart) * 1000.0 /
                              static_cast<double>(frequency.QuadPart);
                s.hot_looked = ~0ull;
                wait_outcome = timed_out ? 2 : 1;
                if (timed_out && s.waits_timed_out++ < 20) {
                    LOG_WARN(kLog, "frame %llu: gave up waiting for the word at %#llx (comparison %u with %#x, mask "
                                   "%#x) after 200 ms; going on",
                             s.frame, address, compare, wanted, mask);
                }
            } else if (s.waits_logged < 40) {
                ++s.waits_logged;
                LOG_INFO(kLog, "frame %llu: a wait for the word at %#llx (comparison %u with %#x, mask %#x) is not met "
                               "yet; the PS4's GPU would wait here",
                         s.frame, address, compare, wanted, mask);
            }
        }
        {
            LARGE_INTEGER wait_to, per_second;
            QueryPerformanceCounter(&wait_to);
            QueryPerformanceFrequency(&per_second);
            Replay::AfterWait(address, wait_outcome,
                              static_cast<u64>((wait_to.QuadPart - wait_from.QuadPart) * 1'000'000 / per_second.QuadPart));
        }
        if (s.frame >= s.waits_report_frame + 600) {
            s.waits_report_frame = s.frame;
            LOG_INFO(kLog, "waits for a memory word up to frame %llu: %llu reached, %llu not met yet when reached, "
                           "%.1f ms spent waiting for them, %llu given up",
                     s.frame, s.waits_seen, s.waits_unmet, s.waits_ms, s.waits_timed_out);
        }
        break;
    }
    case Pm4::kOpNop:
        if (body_words >= 2 && (body[0] & 0xFFFF0000u) == Pm4::kMarkContextUpdate) {
            const u32 first = body[0] & 0xFFFF;
            for (u32 k = 1; k < body_words && first + k - 1 < kSpaceSize; ++k) {
                s.ctx[first + k - 1] = body[k];
            }
        }
        break;
    case Pm4::kOpIndexType:
        if (body_words >= 1) {
            s.index_type = body[0] & 3;
        }
        break;
    case Pm4::kOpNumInstances:
        if (body_words >= 1) {
            s.instances = body[0];
        }
        break;
    case Pm4::kOpDrawIndex2:
        if (body_words >= 4) {
            const u64 from = Tick(s);
            // The packet also sets the index buffer that later indirect and offset draws use.
            s.index_base = body[1] | (static_cast<u64>(body[2] & 0xFFFF) << 32);
            s.index_max = body[0];
            Draw(s, body[1] | (static_cast<u64>(body[2]) << 32), body[3]);
            s.part_ticks[7] += Tick(s) - from;
            SendPiece(s);
        }
        break;
    case Pm4::kOpDrawIndexAuto:
        if (body_words >= 1) {
            const u64 from = Tick(s);
            Draw(s, 0, body[0]);
            s.part_ticks[7] += Tick(s) - from;
            SendPiece(s);
        }
        break;
    case Pm4::kOpDispatchDirect:
        if (body_words >= 3) {
            const u64 from = Tick(s);
            Dispatch(s, s.sh, body[0], body[1], body[2]);
            s.part_ticks[6] += Tick(s) - from;
            SendPiece(s);
        }
        break;
    // Where the arguments of indirect draws and dispatches are (base index 1; 0 is the older
    // name of the same table), and the index buffer of the draws that do not name one.
    case Pm4::kOpSetBase:
        if (body_words >= 3 && (body[0] & 0xF) <= 1) {
            s.indirect_base = body[1] | (static_cast<u64>(body[2] & 0xFFFF) << 32);
        }
        break;
    case Pm4::kOpIndexBase:
        if (body_words >= 2) {
            s.index_base = (body[0] & ~1u) | (static_cast<u64>(body[1] & 0xFFFF) << 32);
        }
        break;
    case Pm4::kOpIndexBufferSize:
        if (body_words >= 1) {
            s.index_max = body[0];
        }
        break;
    case Pm4::kOpDrawIndexOffset2: // maximum size, first index, index count, initiator
        if (body_words >= 3) {
            const u64 from = Tick(s);
            Draw(s, s.index_base + (s.index_type == 1 ? 4ull : 2ull) * body[1], body[2]);
            s.part_ticks[7] += Tick(s) - from;
            SendPiece(s);
        }
        break;
    case Pm4::kOpDrawIndirect:      // offset of the arguments, two registers, initiator
    case Pm4::kOpDrawIndexIndirect: // the same
        if (body_words >= 1) {
            const u64 from = Tick(s);
            DrawIndirect(s, op == Pm4::kOpDrawIndexIndirect, s.indirect_base + body[0], 1, 0);
            s.part_ticks[7] += Tick(s) - from;
            SendPiece(s);
        }
        break;
    case Pm4::kOpDrawIndirectMulti:      // offset, two registers, count, stride, initiator
    case Pm4::kOpDrawIndexIndirectMulti: // the same
        if (body_words >= 5) {
            const u64 from = Tick(s);
            DrawIndirect(s, op == Pm4::kOpDrawIndexIndirectMulti, s.indirect_base + body[0], body[3], body[4]);
            s.part_ticks[7] += Tick(s) - from;
            SendPiece(s);
        }
        break;
    case Pm4::kOpDispatchIndirect: // the graphics queue's form: offset of the group counts, initiator
        if (body_words >= 2) {
            const u64 from = Tick(s);
            Dispatch(s, s.sh, 0, 0, 0, s.indirect_base + body[0]);
            s.part_ticks[6] += Tick(s) - from;
            SendPiece(s);
        }
        break;
    default:
        if (op == Pm4::kOpDrawIndexIndirectCountMulti) {
            ++s.frame_indirect_left; // the number of draws comes from memory too: not drawn yet
            NoteIndirectLeft("DRAW_INDEX_INDIRECT_COUNT_MULTI (the number of draws in memory)");
        }
        break;
    }
}

// gpu_fast_registers: what OnPacket does with these packets, in one loop (no NoteSync: it ignores
// them; Run's own switch only breaks for them). Stops at any other packet, at a type 0 or 2 header,
// at one that runs past the buffer, and at the flip's NOP.
u32 g_fast_runs = 0, g_fast_packets = 0, g_fast_mismatches = 0; // for the pace line

u32 ApplyRegisterPackets(State& s, const u32* words, u32 count, u32 i) {
    while (i < count) {
        const u32 header = words[i];
        if (Pm4::PacketType(header) != 3) {
            break;
        }
        const u32 body_words = Pm4::BodyWords(header);
        if (i + 1 + body_words > count) {
            break;
        }
        const u32* body = words + i + 1;
        switch (Pm4::PacketOp(header)) {
        case Pm4::kOpSetShReg:
        case Pm4::kOpSetContextReg:
        case Pm4::kOpSetUconfigReg: {
            if (body_words >= 2) {
                const u32 op = Pm4::PacketOp(header);
                u32* space = op == Pm4::kOpSetShReg ? s.sh : op == Pm4::kOpSetContextReg ? s.ctx : s.uconfig;
                const u32 first = body[0] & 0xFFFF;
                for (u32 k = 1; k < body_words && first + k - 1 < kSpaceSize; ++k) {
                    space[first + k - 1] = body[k];
                }
            }
            break;
        }
        case Pm4::kOpNop:
            if (body_words >= 1 && body[0] == Pm4::kMarkFlipPatched) {
                return i; // the flip: Run's own way
            }
            if (body_words >= 2 && (body[0] & 0xFFFF0000u) == Pm4::kMarkContextUpdate) {
                const u32 first = body[0] & 0xFFFF;
                for (u32 k = 1; k < body_words && first + k - 1 < kSpaceSize; ++k) {
                    s.ctx[first + k - 1] = body[k];
                }
            }
            break;
        case Pm4::kOpIndexType:
            if (body_words >= 1) {
                s.index_type = body[0] & 3;
            }
            break;
        case Pm4::kOpNumInstances:
            if (body_words >= 1) {
                s.instances = body[0];
            }
            break;
        default:
            return i;
        }
        i += 1 + body_words;
    }
    return i;
}

bool FastRegisters() {
    static const bool on = Config::Get().gpu_fast_registers != 0;
    return on;
}

u32 TakeRegisterPackets(const u32* words, u32 count, u32 i) {
    State& s = GetState();
    static const bool checked = Config::Get().gpu_fast_registers == 2; // read once, as FastRegisters (review N6)
    if (!checked) {
        const u32 next = ApplyRegisterPackets(s, words, count, i);
        g_fast_runs += next != i ? 1 : 0;
        return next;
    }
    // Check: the fast way's register file against the one OnPacket gives for the same packets.
    struct Saved {
        u32 sh[kSpaceSize], ctx[kSpaceSize], uconfig[kSpaceSize];
        u32 index_type, instances;
    };
    static Saved before, fast;
    std::memcpy(before.sh, s.sh, sizeof(s.sh));
    std::memcpy(before.ctx, s.ctx, sizeof(s.ctx));
    std::memcpy(before.uconfig, s.uconfig, sizeof(s.uconfig));
    before.index_type = s.index_type;
    before.instances = s.instances;
    const u32 next = ApplyRegisterPackets(s, words, count, i);
    if (next == i) {
        return i;
    }
    ++g_fast_runs;
    std::memcpy(fast.sh, s.sh, sizeof(s.sh));
    std::memcpy(fast.ctx, s.ctx, sizeof(s.ctx));
    std::memcpy(fast.uconfig, s.uconfig, sizeof(s.uconfig));
    fast.index_type = s.index_type;
    fast.instances = s.instances;
    std::memcpy(s.sh, before.sh, sizeof(s.sh));
    std::memcpy(s.ctx, before.ctx, sizeof(s.ctx));
    std::memcpy(s.uconfig, before.uconfig, sizeof(s.uconfig));
    s.index_type = before.index_type;
    s.instances = before.instances;
    for (u32 at = i; at < next;) {
        const u32 header = words[at];
        const u32 body_words = Pm4::BodyWords(header);
        OnPacket(header, words + at + 1, body_words);
        ++g_fast_packets;
        at += 1 + body_words;
    }
    const bool same = std::memcmp(fast.sh, s.sh, sizeof(s.sh)) == 0 && std::memcmp(fast.ctx, s.ctx, sizeof(s.ctx)) == 0 &&
                      std::memcmp(fast.uconfig, s.uconfig, sizeof(s.uconfig)) == 0 &&
                      fast.index_type == s.index_type && fast.instances == s.instances;
    if (!same && g_fast_mismatches++ < 20) {
        LOG_INFO(kLog, "gpu_fast_registers check: frame %llu, the run of packets at word %u differs from OnPacket's",
                 s.frame, i);
    }
    return next;
}

void Foresee(const u32* words, u32 count, bool compute, u32 queue) {
    State& s = GetState();
    // Before the card has the memory the translator's settings are not final (StartPrepare).
    if (!s.enabled || s.broken || !Config::Get().gpu_compute || s.memory == VK_NULL_HANDLE) {
        return;
    }
    // With the game's files read (StartPrepare, packs_ready) every compute program without textures,
    // in every setup its dispatches use, is already in `prepared` (made or queued), and
    // ForeseeDispatch passes over programs with textures: the walk would find nothing to do.
    static const bool always = Config::Get().gpu_foresee_always;
    if (s.packs_ready && !always && !s.foresee_back) {
        return;
    }
    u32 sh[kSpaceSize];
    const auto found = compute ? s.queue_sh.find(queue) : s.queue_sh.end();
    if (!compute) {
        std::memcpy(sh, s.sh, sizeof(sh));
    } else if (found != s.queue_sh.end() && found->second != nullptr) {
        std::memcpy(sh, found->second.get(), sizeof(sh));
    } else {
        std::memset(sh, 0, sizeof(sh));
    }
    LARGE_INTEGER from;
    QueryPerformanceCounter(&from);
    ForeseeBuffer(s, sh, words, count, 0);
    s.foresee_ms += MillisecondsSince(from);
}

void OnComputePacket(u32 queue, u32 header, const u32* body, u32 body_words) {
    State& s = GetState();
    NoteSync(s, Pm4::PacketOp(header));
    CensusLabels(s, true, Pm4::PacketOp(header), body, body_words);
    auto& sh = s.queue_sh[queue];
    if (sh == nullptr) {
        sh = std::make_unique<u32[]>(kSpaceSize);
        std::memset(sh.get(), 0, sizeof(u32) * kSpaceSize);
    }
    const u32 op = Pm4::PacketOp(header);
    if (op == Pm4::kOpSetShReg && body_words >= 2) {
        const u32 first = body[0] & 0xFFFF;
        for (u32 k = 1; k < body_words && first + k - 1 < kSpaceSize; ++k) {
            sh[first + k - 1] = body[k];
        }
    } else if (op == Pm4::kOpDispatchDirect && body_words >= 3) {
        const u64 from = Tick(s);
        s.in_ring = true; // gpu_times: its card time is the ring's
        Dispatch(s, sh.get(), body[0], body[1], body[2]);
        s.in_ring = false;
        MarkTime(s, false, true); // the ring's time ends here (this reading starts what follows)
        s.part_ticks[6] += Tick(s) - from;
        SendPiece(s);
    } else if (op == Pm4::kOpDispatchIndirect && body_words >= 3) {
        // The compute queues' form: the address of the group counts, then the initiator.
        const u64 from = Tick(s);
        s.in_ring = true;
        Dispatch(s, sh.get(), 0, 0, 0, body[0] | (static_cast<u64>(body[1] & 0xFFFF) << 32));
        s.in_ring = false;
        MarkTime(s, false, true);
        s.part_ticks[6] += Tick(s) - from;
        SendPiece(s);
    }
}

u8* GlobalStore() {
    State& s = GetState();
    if (!s.enabled || s.broken) {
        return nullptr;
    }
    Flush(s, 5); // whatever was recorded or sent ahead may write the store: all of it has to have run
    return s.global_store;
}

// The open occlusion query ends. When none of its slots waits any more (they were all read
// already, or no draw was counted), it gives what it has now.
void CloseOcclusion(State& s) {
    const auto found = s.occlusion_runs.find(s.occlusion_run);
    if (found != s.occlusion_runs.end()) {
        found->second.closed = true;
        if (found->second.waiting == 0) {
            PublishOcclusion(s, found->first, found->second);
            s.occlusion_runs.erase(found);
        }
    }
    s.occlusion_run = 0;
    s.occlusion_block = 0;
}

u64 OcclusionDump(u64 address) {
    State& s = GetState();
    if (!s.enabled || s.broken) {
        return 0;
    }
    if ((address & 8) == 0) { // the first dump of a block: a query opens
        CloseOcclusion(s);    // one left open (its closing dump never came)
        s.occlusion_run = ++s.occlusion_queries;
        s.occlusion_block = address;
        s.occlusion_runs[s.occlusion_run] = State::OcclusionRun{};
        return 0;
    }
    const u64 block = address & ~8ull;
    const auto open = s.occlusion_runs.find(s.occlusion_run);
    const u64 query = s.occlusion_block == block && open != s.occlusion_runs.end() ? open->second.query : 0;
    CloseOcclusion(s);
    const auto found = s.occlusion_count.find(query);
    return query != 0 && found != s.occlusion_count.end() ? found->second.second : 0;
}
bool WritesPending(u64 address, u64 bytes) {
    const State& s = GetState();
    if (!s.enabled || s.broken || s.memory == VK_NULL_HANDLE || bytes == 0 || address + bytes <= s.memory_base ||
        address >= s.memory_base + s.memory_size) {
        return false;
    }
    if (s.batch_unknown || s.flying_unknown != 0) {
        return true;
    }
    const u64 start = address > s.memory_base ? address - s.memory_base : 0, end = address + bytes - s.memory_base;
    const auto meets = [start, end](const std::vector<std::pair<u64, u64>>& ranges) {
        for (const auto& [from, to] : ranges) {
            if (from < end && start < to) {
                return true;
            }
        }
        return false;
    };
    if (meets(s.copy_back) || meets(s.batch_copied) || meets(s.late_copied)) {
        return true;
    }
    const u64 piece_bytes = 4ull * Gcn::kWrittenPieceWords;
    for (const VkBufferCopy& flags : s.late_flags) { // the pieces of the buffers the batches on their way write
        if (flags.srcOffset / 4 * piece_bytes < end && start < (flags.srcOffset + flags.size) / 4 * piece_bytes) {
            return true;
        }
    }
    return false;
}

bool CopyOnCard(bool from_store, u64 from, bool to_store, u64 to, u32 bytes) {
    return CardCopy(GetState(), false, from_store, from, to_store, to, bytes, 0);
}

bool FillOnCard(bool to_store, u64 to, u32 bytes, u32 value) {
    return CardCopy(GetState(), true, false, 0, to_store, to, bytes, value);
}

u64 SentCount() { return GetState().sent_count; }

u64 DoneCount() { return GetState().done_count; }

bool WritesLate() {
    const State& s = GetState();
    return s.enabled && !s.broken && s.late_writes;
}

void Settle(bool call_end) {
    State& s = GetState();
    if (!s.enabled || s.broken || !s.late_writes) {
        return; // nothing sent writes the game's memory: nothing to wait for
    }
    ++s.frame_settles[call_end ? 1 : 0];
    WaitSite site(s, call_end ? 4 : 5);
    FinishAll(s);
}

u64 SentMark() {
    const State& s = GetState();
    return s.enabled && !s.broken && s.timeline != VK_NULL_HANDLE && !s.flying.empty() ? s.timeline_sent : 0;
}

void WaitMark(u64 mark) {
    State& s = GetState(); // only what does not change after the start is read here, and the atomics
    if (mark == 0 || s.timeline == VK_NULL_HANDLE) {
        return;
    }
    LARGE_INTEGER start;
    QueryPerformanceCounter(&start);
    u64 reached = 0;
    if (Vk::vkGetSemaphoreCounterValue(s.g->device, s.timeline, &reached) != VK_SUCCESS) {
        reached = mark; // not known: counted as nothing left
    }
    VkSemaphoreWaitInfo wait{VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO};
    wait.semaphoreCount = 1;
    wait.pSemaphores = &s.timeline;
    wait.pValues = &mark;
    // In steps of 50 ms, so that a failed submission of the batch sender (its value never comes)
    // does not hold this thread for ever.
    while (Vk::vkWaitSemaphores(s.g->device, &wait, 50'000'000ull) == VK_TIMEOUT && !SenderFailed()) {
    }
    s.mark_wait_us.fetch_add(static_cast<u64>(MillisecondsSince(start) * 1000.0), std::memory_order_relaxed);
    s.mark_waits.fetch_add(1, std::memory_order_relaxed);
    s.mark_batches_left.fetch_add(mark > reached ? mark - reached : 0, std::memory_order_relaxed);
}

bool WritesBackByBatch() {
    const State& s = GetState();
    return s.enabled && !s.broken && s.copy_back_pipeline != VK_NULL_HANDLE && s.timeline != VK_NULL_HANDLE;
}

void OnGameCall(bool compute) {
    State& s = GetState();
    ++s.submission;
    if (TrackSyncCall()) {
        g_sync_submission = s.submission;
    }
    if (Config::Get().gpu_times && s.call_notes.size() < 6000 && s.frame_start.QuadPart != 0) {
        LARGE_INTEGER now, frequency;
        QueryPerformanceCounter(&now);
        QueryPerformanceFrequency(&frequency);
        s.call_at = static_cast<double>(now.QuadPart - s.frame_start.QuadPart) * 1000.0 /
                    static_cast<double>(frequency.QuadPart);
        s.call_compute = compute;
        s.call_batches = s.frame_submits;
    }
}

void OnCallEnd() {
    State& s = GetState();
    if (TrackSyncCall()) {
        g_sync_submission = 0;
    }
    if (Config::Get().gpu_times && s.call_notes.size() < 6000 && s.frame_start.QuadPart != 0 && s.call_at >= 0) {
        LARGE_INTEGER now, frequency;
        QueryPerformanceCounter(&now);
        QueryPerformanceFrequency(&frequency);
        const double at = static_cast<double>(now.QuadPart - s.frame_start.QuadPart) * 1000.0 /
                          static_cast<double>(frequency.QuadPart);
        char note[80];
        std::snprintf(note, sizeof(note), "[%s %.1f-%.1f ms, %u batches] ", s.call_compute ? "compute" : "graphics",
                      s.call_at, at, s.frame_submits - s.call_batches);
        s.call_notes += note;
        s.call_at = -1;
    }
}

void OnSubmitTime(bool starting, bool compute) {
    State& s = GetState();
    if (TrackSyncCall()) {
        s.sync_submission = starting ? g_sync_submission : 0;
        s.sync_call = s.sync_submission == 0 ? kOutsideCall : compute ? kComputeCall : kGraphicsCall;
    }
    if (!Config::Get().gpu_times) {
        return;
    }
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    // The processor's time this thread got in here (its cycles), next to the time on the clock:
    // the difference is time it stood still (waiting for the card, for a lock, for a processor).
    ULONG64 cycles = 0;
    QueryThreadCycleTime(GetCurrentThread(), &cycles);
    if (starting) {
        s.inside_start = now;
        s.inside_cycles_start = cycles;
    } else if (s.inside_start.QuadPart != 0) {
        LARGE_INTEGER frequency;
        QueryPerformanceFrequency(&frequency);
        s.frame_inside_ms += static_cast<double>(now.QuadPart - s.inside_start.QuadPart) * 1000.0 /
                             static_cast<double>(frequency.QuadPart);
        s.pace_inside_cycles += cycles - s.inside_cycles_start;
        s.inside_start.QuadPart = 0;
    }
}

void OnSubmitEnd(bool settling, const char* by) {
    State& s = GetState();
    if (!settling && !Config::Get().gpu_flush_submits) {
        return; // what is recorded goes with the next write the game can see, or with the frame
    }
    if (!s.broken && s.recording && s.recorded_draws != 0) {
        s.flush_by = by; // gpu_times: the packet that cut the batch, in the frame's list of batches
        Flush(s, settling ? 4 : 1);
        s.flush_by = nullptr;
    }
}

bool HasRecorded() {
    const State& s = GetState();
    return !s.broken && s.recording && s.recorded_draws != 0;
}

u64 FlushCount() { return GetState().flush_count; }

void NoteWrite(u64 address, u64 bytes) {
    Replay::NotePortWrite(address, bytes); // a recording records these pages whatever their bytes
    State& s = GetState();
    if (!s.enabled || s.broken || s.memory == s.host_memory || s.memory == VK_NULL_HANDLE || bytes == 0 ||
        address < s.memory_base || address >= s.memory_base + s.memory_size) {
        return;
    }
    const u64 start = (address - s.memory_base) & ~0xFFFull;
    u64 end = (address - s.memory_base + bytes + 0xFFF) & ~0xFFFull;
    end = end < s.memory_size ? end : s.memory_size;
    if (!s.noted.empty() && s.noted.back().first <= start && start <= s.noted.back().second) {
        s.noted.back().second = end > s.noted.back().second ? end : s.noted.back().second;
    } else {
        s.noted.push_back({start, end});
    }
}

void ForgetPicturesIn(u64 address, u64 bytes) {
    State& s = GetState();
    if (s.by_address.empty() || bytes == 0) {
        return;
    }
    bool changed = false;
    for (const auto& [alias, pictures] : s.by_address) {
        if (alias < address || alias - address >= bytes) {
            continue;
        }
        for (Target* picture : pictures) {
            if (picture->retired) {
                continue;
            }
            picture->retired = true;
            changed = true;
            LOG_INFO(kLog, "frame %llu: forget_freed_pictures: released block %#llx + %#llx, retired picture "
                           "%#llx (alias %#llx, %ux%u, %u layers, Vulkan format %d, last drawn in frame %llu)",
                     s.frame, address, bytes, picture->address, alias, picture->width, picture->height, picture->layers,
                     picture->format, picture->written_in_frame);
        }
    }
    if (!changed) {
        return;
    }
    const auto retired = [](const Target* picture) { return picture != nullptr && picture->retired; };
    // A picture can have colour layer or depth stencil aliases outside the released range.
    for (auto it = s.by_address.begin(); it != s.by_address.end();) {
        std::erase_if(it->second, retired);
        it = it->second.empty() ? s.by_address.erase(it) : std::next(it);
    }
    ++s.target_changes;
    if (s.in_scope && (retired(s.scope.depth) || std::any_of(s.scope.colours.begin(), s.scope.colours.end(), retired))) {
        EndScope(s);
    }
    for (Target*& colour : s.pass_colours) {
        if (retired(colour)) {
            colour = nullptr;
        }
    }
    if (retired(s.pass_depth)) {
        s.pass_depth = nullptr;
    }
    if (retired(s.fsr_native_colour)) {
        s.fsr_native_colour = nullptr;
    }
    // The images, views and their slots remain valid for work already recorded or submitted.
}

void PresentWindow(const Host::Presenter::Target& window) {
    State& s = GetState();
    DrainSender(s); // a compute submission may have queued work during the VideoOut wait
    if (!s.broken) {
        Host::Presenter::PresentTarget(window);
    }
}

void OnFlip(Host::Presenter::Target* deferred_window) {
    // The programs' code is compared with the game's memory every 16th frame: every frame cost the
    // walker 0.14 ms (replays, 03/12/2026); a program replaced at the same address is seen within 16.
    static u32 code_epoch_frames = 0;
    if ((++code_epoch_frames & 15) == 0) {
        Gcn::NextCodeEpoch();
    }
    Sampler::OnFrame(); // cpu_samples: the looks at this thread start with its first frame
    State& s = GetState();
    if (s.broken) {
        return;
    }
    EndPass(s);
    s.pass_number = 0;
    if (Config::Get().upscaler_camera_cuts && Host::Upscaler::Ready(s.upscaler)) {
        // The guest can omit the motion pass on a cut. Keep its event for the next eligible frame.
        SampleUpscalerCamera(s, true);
    }
    Present(s, deferred_window);
    if (Config::Get().moment_report) {
        AcquireSRWLockShared(&s.pipeline_content_lock);
        const size_t pipelines = std::count_if(s.pipeline_content.begin(), s.pipeline_content.end(),
            [](const auto& item) { return item.second.state == Pipeline::kWaiting; });
        ReleaseSRWLockShared(&s.pipeline_content_lock);
        size_t textures = s.textures.Pending();
        for (const auto& batch : s.batches) {
            textures += batch.card_pending;
        }
        DebugMoment::RendererFrame(s.frame, pipelines, textures);
    }
    s.total_draws += s.frame_draws;
    s.total_frames += 1;
    const ULONGLONG now = GetTickCount64();
    const u32 left_out = s.frame_waiting + s.frame_no_vertex + s.frame_no_pixel + s.frame_other;
    if (s.frame_waiting != 0) {
        ++s.waiting_frames;
        s.last_waiting_frame = s.frame;
    }
    if (now - s.last_log >= 10000) {
        s.last_log = now;
        if (s.waiting_draws != s.waiting_draws_before) {
            LOG_INFO(kLog, "frame %llu: since the last of these lines %llu draws were left out while their pipeline "
                           "was made, in %u frames (%llu of them into a picture the game did not draw into again in "
                           "the next frame); they waited for: vertex program %llu, pixel program %llu, a "
                           "texture's pixels %llu, pipeline %llu; %u pipelines made so far",
                     s.frame, s.waiting_draws - s.waiting_draws_before, s.waiting_frames - s.waiting_frames_before,
                     s.waiting_lost - s.waiting_lost_before, s.waiting_cause[0] - s.waiting_cause_before[0],
                     s.waiting_cause[1] - s.waiting_cause_before[1], s.waiting_cause[2] - s.waiting_cause_before[2],
                     s.waiting_cause[3] - s.waiting_cause_before[3], s.made.load());
        }
        std::memcpy(s.waiting_cause_before, s.waiting_cause, sizeof(s.waiting_cause));
        s.waiting_draws_before = s.waiting_draws;
        s.waiting_frames_before = s.waiting_frames;
        s.waiting_lost_before = s.waiting_lost;
        LOG_INFO(kLog, "frame %llu: %u draws, %u clears and %u dispatches by the card, %u draws that "
                       "draw nothing; left out: %u waiting for a pipeline, %u without vertex program, "
                       "%u without pixel program, %u other, %u dispatches",
                 s.frame, s.frame_draws, s.frame_clears, s.frame_dispatches, s.frame_nothing,
                 s.frame_waiting, s.frame_no_vertex, s.frame_no_pixel, s.frame_other,
                 s.frame_dispatches_left);
        // What piles up over a long run: texture slots (given back when idle), pipelines, pictures.
        const Textures::Cache::Use use = s.textures.Usage();
        LOG_INFO(kLog, "frame %llu: texture slots in use %u of %u flat and %u of %u volume (%u given back so far); "
                       "%zu textures seen, %llu MiB sent, %u without a slot or not readable; %u pipelines made; "
                       "%zu pictures drawn into; %zu compute programs; %u indirect draws and dispatches, %u not "
                       "drawn; %llu frames not shown so far (no window image free, longest run: %llu frames)",
                 s.frame, use.flat, Gcn::kTextureSlots - 1, use.volume, Gcn::kVolumeTextureSlots - 1, use.given_back,
                 use.seen, use.bytes >> 20, use.refused, s.made.load(), s.targets.size(), s.compute_programs.size(),
                 s.frame_indirect, s.frame_indirect_left,
                 Host::Presenter::TargetsSkipped(), Host::Presenter::LongestTargetSkip());
        if (s.census && s.census_count[0] != 0) { // gpu_queue_census
            std::string samples;
            for (const std::string& sample : s.census_samples) {
                samples += " " + sample;
            }
            LOG_INFO(kLog, "frame %llu: gpu_queue_census: %llu ring parts sent beside %llu drawing batches; %llu would "
                           "wait for drawing still on the card by 4 KiB page, %llu by 256 KiB part; %llu with a side "
                           "whose writes are not followed, %llu with too many ranges; the youngest drawing met by page: "
                           "%llu its own batch (drawing recorded before the ring's work), %llu earlier this frame, %llu "
                           "last frame, %llu older; by kind: %llu the ring's program writes meet drawing, %llu the ring "
                           "reads what drawing programs write, %llu the ring's uploads meet drawing, %llu the ring reads "
                           "pages the drawing's uploads copy; the game's own waits: the "
                           "rings polled %llu times, %llu of them a label the drawing writes; the drawing polled %llu "
                           "times, %llu of them a label a ring writes; first places:%s",
                     s.frame, s.census_count[0], s.census_count[5], s.census_count[1], s.census_count[2],
                     s.census_count[3], s.census_count[4], s.census_age[0], s.census_age[1], s.census_age[2],
                     s.census_age[3], s.census_kind[0], s.census_kind[1], s.census_kind[2], s.census_kind[3],
                     s.census_waits[0],
                     s.census_waits[1], s.census_waits[2], s.census_waits[3], samples.c_str());
            std::fill(std::begin(s.census_kind), std::end(s.census_kind), 0ull);
            std::fill(std::begin(s.census_waits), std::end(s.census_waits), 0ull);
            std::fill(std::begin(s.census_count), std::end(s.census_count), 0ull);
            std::fill(std::begin(s.census_age), std::end(s.census_age), 0ull);
            s.census_samples.clear();
        }
        if (Config::Get().gpu_times && s.frame > s.ring_from_frame) { // the second card queue's step 0
            LOG_INFO(kLog, "frame %llu: the compute rings' work (the game's particles) ran %.3f ms a frame on the card "
                           "over the last %llu frames (gpu_times; %llu readings of the card's clock left out so far, batches full)",
                     s.frame, s.ring_ms / static_cast<double>(s.frame - s.ring_from_frame), s.frame - s.ring_from_frame,
                     s.time_marks_dropped);
            s.ring_ms = 0;
            s.ring_from_frame = s.frame;
        }
        // The card's memory and the port's own parts of it (05/12/2026). What the parts do not add up
        // to is the driver's, DLSS's and frame generation's.
        if (s.card_budget != 0) {
            const u64 mirror = s.memory == s.host_memory ? 0
                               : s.sparse            ? s.resident_blocks * s.sparse_block
                                                     : s.memory_size;
            const u64 flags = 4ull * s.written_pieces + s.memory_size / 64;
            LOG_INFO(kLog, "frame %llu: card memory: Windows lets the port use %llu MiB, it uses %llu MiB; the copy of "
                           "the game's memory %llu MiB and its written flags %llu MiB, textures %llu MiB held (%llu MiB "
                           "of pixels, allowance %llu MiB), pictures drawn into %llu MiB",
                     s.frame, s.card_budget >> 20, s.card_usage >> 20, mirror >> 20, flags >> 20,
                     Textures::CardBytes() >> 20, s.textures.ResidentBytes() >> 20, s.textures.Budget() >> 20,
                     s.target_bytes >> 20);
        }
            if (s.sparse) {
                LOG_INFO(kLog, "frame %llu: gpu_mirror_sparse: %llu of %zu blocks have card memory; given while "
                               "running: %llu blocks in %u times, %.1f ms in all; %llu writes left on blocks "
                               "without memory (%llu blocks owed), %llu pieces written by programs on blocks without; "
                               "reserve pieces used %u, %zu left",
                         s.frame, s.resident_blocks, s.resident.size(), s.sparse_added, s.sparse_times,
                         s.sparse_ms, s.sparse_missed, s.sparse_owed, s.sparse_lost, s.sparse_reserve_used,
                         s.sparse_reserve.size());
            }
        // gpu_look_audit: which parts of that copy the card ever reads (the census for a smaller copy).
        if (!s.chunk_asked_frame.empty()) {
            u64 programs = 0, textures_only = 0, written_only = 0, never = 0, never_zero = 0, written_zero = 0;
            // Of the parts no program reads, those whose bytes in the game's memory are all zero now: a part
            // the game never wrote still holds on the card what the first whole copy took (a smaller copy
            // could leave those out and read zero there, as today). Read in the game's own pages.
            const auto zero = [&](size_t n) {
                const u64* words = reinterpret_cast<const u64*>(s.memory_base + n * kSyncChunk);
                const u64 count = std::min<u64>(kSyncChunk, s.memory_size - n * kSyncChunk) / 8;
                for (u64 i = 0; i < count; ++i) {
                    if (words[i] != 0) {
                        return false;
                    }
                }
                return true;
            };
            for (size_t n = 0; n < s.chunk_asked_frame.size(); ++n) {
                if (s.chunk_asked_frame[n] != 0) {
                    ++programs;
                } else if (s.chunk_texture_frame[n] != 0) {
                    ++textures_only;
                } else if (s.chunk_written[n] != 0) {
                    ++written_only;
                    written_zero += zero(n) ? 1 : 0;
                } else {
                    ++never;
                    never_zero += zero(n) ? 1 : 0;
                }
            }
            LOG_INFO(kLog, "frame %llu: the copy of the game's memory by 256 KiB part since the start: %llu MiB read "
                           "by programs, %llu MiB only under textures, %llu MiB only written by the game (%llu MiB of it "
                           "all zero now), %llu MiB never touched (%llu MiB of it all zero)",
                     s.frame, programs / 4, textures_only / 4, written_only / 4, written_zero / 4, never / 4,
                     never_zero / 4);
        }
        // One line the launcher copies into the session's summary: what went wrong so far, in all.
        LOG_INFO("health", "totals at frame %llu: %llu draws left out while something was prepared (%llu of them into a "
                           "picture not drawn again in the next frame), %llu dispatches left out, %u views of pictures "
                           "without a slot, %u textures without a slot or not readable, %llu reads of the white "
                           "stand-in by %zu textures, %u vertex and %u pixel programs not translated, %u texture slots "
                           "held by views of pictures",
                 s.frame, s.waiting_draws, s.waiting_lost, s.health_dispatches_left, use.views_refused, use.refused,
                 s.health_white_reads, s.health_white.size(), s.vertex_failed, s.pixel_failed, use.view_slots);
        LARGE_INTEGER end, frequency;
        QueryPerformanceCounter(&end);
        QueryPerformanceFrequency(&frequency);
        LOG_INFO(kLog, "frame %llu took %.1f ms from the flip before it: %u batches sent to the card, %.1f ms "
                       "sending them and waiting for it; %u pages the game wrote (%u KiB) copied into the card",
                 s.frame,
                 s.frame_start.QuadPart != 0 ? static_cast<double>(end.QuadPart - s.frame_start.QuadPart) * 1000.0 /
                                                   static_cast<double>(frequency.QuadPart)
                                             : 0.0,
                 s.frame_submits, s.frame_submit_ms, s.frame_synced_pages, 4 * s.frame_synced_pages);
        LOG_INFO(kLog, "frame %llu: %llu KiB written by compute programs copied back to the game's pages; "
                       "%u pieces the game had written too; %u batches that write memory sent without "
                       "waiting, %u times a page the game wrote lay in a buffer of theirs; full waits "
                       "asked for: %u by copies of the command stream, %u by the end of a call; %u copies of "
                       "the command stream made by the card",
                 s.frame, s.frame_copied_back >> 10, s.frame_write_conflicts, s.frame_late, s.frame_late_met,
                 s.frame_settles[0], s.frame_settles[1], s.frame_card_copies);
        if (!s.batch_notes.empty()) {
            LOG_INFO(kLog, "frame %llu's batches: %s", s.frame, s.batch_notes.c_str());
        }
        if (!s.call_notes.empty()) {
            LOG_INFO(kLog, "frame %llu's calls: %s", s.frame, s.call_notes.c_str());
        }
        u64 hot_bytes = 0;
        for (const auto& [start, end] : s.hot_runs) {
            hot_bytes += end - start;
        }
        LOG_INFO(kLog, "frame %llu: %zu hot parts of the game's memory, %llu MiB in all; %u layout changes of "
                       "pictures, %u copies of a picture read while it is drawn into, %u barriers after "
                       "compute writes",
                 s.frame, s.hot_runs.size(), hot_bytes >> 20, g_frame_layout_changes, g_frame_read_copies,
                 s.frame_compute_barriers);
        LOG_INFO(kLog, "frame %llu: %.1f ms finding the written pages; batches sent because: a submission "
                       "ended %u, the game was about to see a write %u (%u of them without waiting), a texture "
                       "had to be sent %u, a new view of a picture %u, the frame ended %u, a long batch "
                       "cut in pieces %u, other %u",
                 s.frame, s.frame_sync_ms, s.flush_reasons[1], s.flush_reasons[4], s.frame_ahead,
                 s.flush_reasons[2], s.flush_reasons[3], s.flush_reasons[6], s.flush_reasons[7],
                 s.flush_reasons[0] + s.flush_reasons[5]);
        if (!s.pass_time.empty()) { // gpu_times: where the card's time of this frame went
            std::vector<std::pair<double, std::pair<u32, bool>>> order;
            for (const auto& [what, ms] : s.pass_time) {
                order.push_back({ms, what});
            }
            std::sort(order.begin(), order.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
            LOG_INFO(kLog, "frame %llu: the card worked %.1f ms in all; the costliest parts:", s.frame,
                     s.frame_card_ms);
            for (size_t i = 0; i < order.size() && i < 16; ++i) {
                const auto& [ms, what] = order[i];
                LOG_INFO(kLog, "    pass %3u, %s: %6.2f ms for %u %s, %u starts of drawing", what.first,
                         what.second ? "compute" : "draws  ", ms, PassWork(s, what.first, what.second),
                         what.second ? "dispatches" : "draws", what.second ? 0 : s.pass_scopes[what.first]);
            }
            if (!s.program_time.empty() && s.frame > s.program_time_frames) { // gpu_program_times
                const double frames = static_cast<double>(s.frame - s.program_time_frames);
                std::vector<std::pair<double, u64>> programs;
                double all = 0.0;
                u64 dispatches = 0;
                for (const auto& [program, time] : s.program_time) {
                    programs.push_back({time.first, program});
                    all += time.first;
                    dispatches += time.second;
                }
                std::sort(programs.begin(), programs.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
                LOG_INFO(kLog, "compute programs alone on the card since the last report: %.2f ms a frame in %.0f dispatches "
                               "a frame, %zu programs; the costliest:",
                         all / frames, static_cast<double>(dispatches) / frames, programs.size());
                for (size_t i = 0; i < programs.size() && i < 20; ++i) {
                    const auto& time = s.program_time[programs[i].second];
                    LOG_INFO(kLog, "    %#llx (%08X): %6.3f ms a frame, %5.1f dispatches a frame, %6.1f us each",
                             programs[i].second, s.program_names[programs[i].second], time.first / frames,
                             static_cast<double>(time.second) / frames, 1000.0 * time.first / time.second);
                }
                s.program_time.clear();
                s.program_time_frames = s.frame;
            }
        }
    }
    if (Config::Get().gpu_times && s.frame_start.QuadPart != 0) { // every frame's time, for the pace
        LARGE_INTEGER end, frequency;
        QueryPerformanceCounter(&end);
        QueryPerformanceFrequency(&frequency);
        const double ms = static_cast<double>(end.QuadPart - s.frame_start.QuadPart) * 1000.0 /
                          static_cast<double>(frequency.QuadPart);
        if (s.inside_start.QuadPart != 0) { // the submission that carries the flip, up to here
            s.frame_inside_ms += static_cast<double>(end.QuadPart - s.inside_start.QuadPart) * 1000.0 /
                                 static_cast<double>(frequency.QuadPart);
        }
        s.pace_ms += ms;
        s.pace_frames += 1;
        if (Config::Get().gpu_track_census) { // the parts whose quiet reaches each length this frame
            for (const u64 written : s.chunk_written) {
                if (written < s.frame) {
                    s.census_quiet[0] += s.frame - written == kCensusLong ? 1 : 0;
                    s.census_quiet[1] += s.frame - written == kCensusShort ? 1 : 0;
                }
            }
        }
        s.pace_slowest = ms > s.pace_slowest ? ms : s.pace_slowest;
        s.pace_card_ms += s.frame_card_ms;
        s.pace_wait_ms += s.frame_submit_ms;
        s.pace_sync_ms += s.frame_sync_ms;
        s.pace_inside_ms += s.frame_inside_ms;
        for (u32 n = 0; n < 10; ++n) {
            s.pace_wait_site_ms[n] += s.frame_wait_ms[n];
        }
        const u64 ticks = __rdtsc() - s.frame_ticks_start; // the frame in the processor's ticks: their length
        for (u32 n = 0; n < 8 && ticks != 0; ++n) {
            s.pace_part_ms[n] += static_cast<double>(s.part_ticks[n]) * ms / static_cast<double>(ticks);
        }
        for (u32 n = 0; n < 5 && ticks != 0; ++n) {
            s.pace_pixel_ms[n] += static_cast<double>(s.pixel_ticks[n]) * ms / static_cast<double>(ticks);
        }
        if (ms > 400.0) {
            LOG_INFO(kLog, "frame %llu was slow: %.0f ms (%u batches, %.1f ms waiting for the card, %.1f ms "
                           "finding written pages, %u conflicts)",
                     s.frame, ms, s.frame_submits, s.frame_submit_ms, s.frame_sync_ms, s.frame_write_conflicts);
        }
        if (s.pace_frames == 50) {
            LOG_INFO(kLog, "pace: the last 50 frames took %.1f ms each on average (slowest %.0f ms): %.1f ms "
                           "of card work, %.1f ms sending and waiting, %.1f ms finding written pages; the "
                           "game's submissions spent %.1f ms in here, so %.1f ms were the game's own",
                     s.pace_ms / 50, s.pace_slowest, s.pace_card_ms / 50, s.pace_wait_ms / 50,
                     s.pace_sync_ms / 50, s.pace_inside_ms / 50, (s.pace_ms - s.pace_inside_ms) / 50);
            {
                static const u64 tsc_rate = Kernel::Time::TscFrequency();
                LARGE_INTEGER per_second;
                QueryPerformanceFrequency(&per_second);
                const double sender_ms = static_cast<double>(GetSender().send_ticks.exchange(0, std::memory_order_relaxed)) *
                                         1000.0 / static_cast<double>(per_second.QuadPart);
                LOG_INFO(kLog, "pace, the processor's time the walker's thread got in here: %.1f ms a frame; sending "
                               "batches ahead (the calls that hand them to the driver): %.1f ms a frame on the walker, "
                               "%.1f ms on the batch sender (gpu_submit_thread)",
                         tsc_rate != 0 ? static_cast<double>(s.pace_inside_cycles) * 1000.0 /
                                             static_cast<double>(tsc_rate) / 50
                                       : 0.0,
                         s.pace_send_ms / 50, sender_ms / 50);
                s.pace_inside_cycles = 0;
                s.pace_send_ms = 0;
                PROCESS_MEMORY_COUNTERS counters{};
                counters.cb = sizeof(counters);
                static DWORD faults_before = 0;
                if (K32GetProcessMemoryInfo(GetCurrentProcess(), &counters, sizeof(counters))) {
                    LOG_INFO(kLog, "pace, lists: %lu page faults of the process a frame; %zu batches on their way, "
                                   "%zu flag ranges of theirs, %zu ranges to look at, %zu pictures",
                             (counters.PageFaultCount - faults_before) / 50, s.flying.size(), s.late_flags.size(),
                             s.must_look.size(), s.targets.size());
                    faults_before = counters.PageFaultCount;
                }
            }
            LOG_INFO(kLog, "pace, the walker's own time: draws %.1f ms (targets %.1f, asking for memory %.1f, "
                           "vertex programs %.1f, pixel programs %.1f, pipelines %.1f, recording %.1f), "
                           "dispatches %.1f ms; waits and page finding inside them count too; %.0f draws' "
                           "pictures a frame, %.0f of them as the draw before (gpu_target_memo)",
                     s.pace_part_ms[7] / 50, s.pace_part_ms[0] / 50, s.pace_part_ms[1] / 50,
                     s.pace_part_ms[2] / 50, s.pace_part_ms[3] / 50, s.pace_part_ms[4] / 50,
                     s.pace_part_ms[5] / 50, s.pace_part_ms[6] / 50,
                     static_cast<double>(s.pace_target_asks) / 50, static_cast<double>(s.pace_target_reused) / 50);
            s.pace_target_asks = s.pace_target_reused = 0;
            LOG_INFO(kLog, "pace, finding written pages: the whole look %.1f ms, the hot parts %.1f ms, the "
                           "parts asked for %.1f ms, taking the bytes and the rest %.1f ms; %.0f questions a frame on "
                           "this thread over %.0f pages",
                     s.pace_sync_part_ms[0] / 50, s.pace_sync_part_ms[1] / 50, s.pace_sync_part_ms[2] / 50,
                     (s.pace_sync_ms - s.pace_sync_part_ms[0] - s.pace_sync_part_ms[1] - s.pace_sync_part_ms[2]) / 50,
                     static_cast<double>(s.pace_looks) / 50, static_cast<double>(s.pace_looked_pages) / 50);
            if (s.pace_stage_helped != 0) {
                LOG_INFO(kLog, "pace, gpu_stage_copy_helper: %.1f looks a frame had their bytes copied by two threads",
                         static_cast<double>(s.pace_stage_helped) / 50);
                s.pace_stage_helped = 0;
            }
            if (Config::Get().gpu_look_counts) {
                LogSyncLookPace(s);
            }
            LOG_INFO(kLog, "pace, full waits inside the looks in 50 frames: %u for a page in a buffer a batch on its way "
                           "writes, %u for room to stage pages", s.pace_late_met, s.pace_stage_waits);
            const u32 looks = s.whole_looks.exchange(0, std::memory_order_relaxed);
            const u64 look_us = s.whole_look_us.exchange(0, std::memory_order_relaxed);
            LOG_INFO(kLog, "pace, the early whole look on its helper: %u looks in 50 frames, %.2f ms each",
                     looks, looks != 0 ? static_cast<double>(look_us) / 1000.0 / looks : 0.0);
            const u64 mark_waits = s.mark_waits.exchange(0, std::memory_order_relaxed);
            const u64 mark_us = s.mark_wait_us.exchange(0, std::memory_order_relaxed);
            const u64 mark_left = s.mark_batches_left.exchange(0, std::memory_order_relaxed);
            LOG_INFO(kLog, "pace, the gpu deliverer's waits for the card (the game waits for the writes it then "
                           "makes): %.2f ms a frame, %.1f waits a frame, %.1f batches still to run when one began",
                     static_cast<double>(mark_us) / 1000.0 / 50, static_cast<double>(mark_waits) / 50,
                     mark_waits != 0 ? static_cast<double>(mark_left) / mark_waits : 0.0);
            if (s.look_frames != 0) { // gpu_look_audit
                const double f = static_cast<double>(s.look_frames);
                LOG_INFO(kLog, "pace, what the whole look finds (pages a frame): %.0f, of them %.0f in parts a program's "
                               "reads asked for in the next frame (its batch finds them anyway), %.0f in parts only a "
                               "texture used, %.0f in parts nothing read",
                         static_cast<double>(s.look_pages) / f, static_cast<double>(s.look_by_programs) / f,
                         static_cast<double>(s.look_by_textures) / f,
                         static_cast<double>(s.look_pages - s.look_by_programs - s.look_by_textures) / f);
                s.look_pages = s.look_by_programs = s.look_by_textures = s.look_frames = 0;
            }
            WaitForAsker(); // the counters are the helper's while it has notes (gpu_touch_thread)
            if (s.touch_programs != 0) { // gpu_touch_analysed, gpu_touch_audit
                LOG_INFO(kLog, "pace, a draw's reads from its programs' analysis (a frame): %.0f programs, %.0f of them "
                               "guessed from their user data; parts asked only by the way in use %.0f, only by the "
                               "other way %.0f, by both %.0f",
                         static_cast<double>(s.touch_programs) / 50, static_cast<double>(s.touch_guessed) / 50,
                         static_cast<double>(s.audit_only_real) / 50, static_cast<double>(s.audit_only_other) / 50,
                         static_cast<double>(s.audit_both) / 50);
                s.touch_programs = s.touch_guessed = s.audit_only_real = s.audit_only_other = s.audit_both = 0;
            }
            LOG_INFO(kLog, "pace, recording: %.0f draws a frame, their state changed %.0f times (%.0f calls), %.0f "
                           "pipelines bound (because of: both programs %.0f, only the vertex program %.0f, only the pixel "
                           "program %.0f, only blending or the write mask %.0f, only the primitive %.0f, only the formats "
                           "%.0f, other %.0f)",
                     static_cast<double>(s.pace_recorded) / 50, static_cast<double>(s.pace_state_sets) / 50,
                     static_cast<double>(s.pace_state_calls) / 50, static_cast<double>(s.pace_pipeline_binds) / 50,
                     static_cast<double>(s.pace_bind_reasons[0]) / 50, static_cast<double>(s.pace_bind_reasons[5]) / 50,
                     static_cast<double>(s.pace_bind_reasons[6]) / 50, static_cast<double>(s.pace_bind_reasons[1]) / 50,
                     static_cast<double>(s.pace_bind_reasons[2]) / 50, static_cast<double>(s.pace_bind_reasons[3]) / 50,
                     static_cast<double>(s.pace_bind_reasons[4]) / 50);
            s.pace_recorded = s.pace_state_sets = s.pace_state_calls = s.pace_pipeline_binds = 0;
            std::memset(s.pace_bind_reasons, 0, sizeof(s.pace_bind_reasons));
            s.pace_looks = s.pace_looked_pages = 0;
            s.pace_late_met = s.pace_stage_waits = 0;
            std::string sites;
            for (u32 n = 0; n < 10; ++n) {
                if (s.pace_wait_site_ms[n] >= 0.05 * 50) {
                    char part[96];
                    std::snprintf(part, sizeof(part), "%s%s %.1f", sites.empty() ? "" : ", ", kWaitSiteNames[n],
                                  s.pace_wait_site_ms[n] / 50);
                    sites += part;
                }
            }
            LOG_INFO(kLog, "pace, waiting for the card by reason (ms a frame): %s", sites.c_str());
            std::memset(s.pace_wait_site_ms, 0, sizeof(s.pace_wait_site_ms));
            LOG_INFO(kLog, "pace, choosing pixel programs: reading resources %.1f ms, setup and pictures %.1f, "
                           "variant %.1f, texture slots %.1f, samplers %.1f; %.0f a frame, %.0f of them as the draw "
                           "before (gpu_pixel_memo), %.0f of those with other user data but the same textures "
                           "(gpu_pixel_memo_textures)",
                     s.pace_pixel_ms[0] / 50, s.pace_pixel_ms[1] / 50, s.pace_pixel_ms[2] / 50, s.pace_pixel_ms[3] / 50,
                     s.pace_pixel_ms[4] / 50, static_cast<double>(s.pace_pixel_asks) / 50,
                     static_cast<double>(s.pace_pixel_reused) / 50, static_cast<double>(s.pace_pixel_same_textures) / 50);
            if (WideMode() != 0) {
                WideMemo& wide = GetWide();
                LOG_INFO(kLog, "pace, gpu_wide_memo (a frame): %.0f answers kept and taken, %.0f not found, %.0f no longer "
                               "holding (%.0f pictures, %.0f texture cache), %.0f with a texture to look at again, %.0f "
                               "kept; check: %.0f the same, %.2f different; pictures changed %.1f and texture entries %.1f "
                               "times a frame",
                         static_cast<double>(wide.hits) / 50, static_cast<double>(wide.misses) / 50,
                         static_cast<double>(wide.stale) / 50, static_cast<double>(wide.stale_targets) / 50,
                         static_cast<double>(wide.stale_structure) / 50, static_cast<double>(wide.unsteady) / 50,
                         static_cast<double>(wide.stores) / 50, static_cast<double>(wide.check_same) / 50,
                         static_cast<double>(wide.check_differ) / 50,
                         static_cast<double>(s.target_changes - wide.last_changes) / 50,
                         static_cast<double>(s.textures.Structure() - wide.last_structure) / 50);
                wide.last_changes = s.target_changes;
                wide.last_structure = s.textures.Structure();
                wide.stale_targets = wide.stale_structure = 0;
                wide.hits = wide.misses = wide.stale = wide.unsteady = wide.stores = wide.check_same = wide.check_differ = 0;
            }
            if (Config::Get().gpu_fast_registers != 0) {
                LOG_INFO(kLog, "pace, gpu_fast_registers (a frame): %.0f runs of register packets taken in one loop; "
                               "check: %.0f packets replayed, %u runs different in all",
                         static_cast<double>(g_fast_runs) / 50, static_cast<double>(g_fast_packets) / 50, g_fast_mismatches);
                g_fast_runs = g_fast_packets = 0;
            }
            s.pace_pixel_asks = s.pace_pixel_reused = s.pace_pixel_same_textures = 0;
            std::memset(s.pace_pixel_ms, 0, sizeof(s.pace_pixel_ms));
            if (Config::Get().gpu_track_census) {
                LOG_INFO(kLog, "pace, census for tracking by protection (parts of 256 KiB, a frame): after %llu quiet "
                               "frames %.2f reached it and %.2f were written again; after %llu: %.2f and %.2f",
                         kCensusLong, static_cast<double>(s.census_quiet[0]) / 50,
                         static_cast<double>(s.census_wakes[0]) / 50, kCensusShort,
                         static_cast<double>(s.census_quiet[1]) / 50, static_cast<double>(s.census_wakes[1]) / 50);
                LOG_INFO(kLog, "pace, census, the parts asked for (a frame): questions only about parts quiet %llu "
                               "frames %.1f (%.2f ms), the others %.1f (%.2f ms); parts asked about %.1f quiet and %.1f not",
                         kCensusLong, static_cast<double>(s.census_asked_questions[0]) / 50, s.census_asked_ms[0] / 50,
                         static_cast<double>(s.census_asked_questions[1]) / 50, s.census_asked_ms[1] / 50,
                         static_cast<double>(s.census_asked_parts[0]) / 50,
                         static_cast<double>(s.census_asked_parts[1]) / 50);
                std::memset(s.census_wakes, 0, sizeof(s.census_wakes));
                std::memset(s.census_quiet, 0, sizeof(s.census_quiet));
                std::memset(s.census_asked_questions, 0, sizeof(s.census_asked_questions));
                std::memset(s.census_asked_parts, 0, sizeof(s.census_asked_parts));
                std::memset(s.census_asked_ms, 0, sizeof(s.census_asked_ms));
            }
            std::memset(s.pace_part_ms, 0, sizeof(s.pace_part_ms));
            std::memset(s.pace_sync_part_ms, 0, sizeof(s.pace_sync_part_ms));
            s.pace_ms = s.pace_card_ms = s.pace_wait_ms = s.pace_sync_ms = s.pace_slowest = 0;
            s.pace_inside_ms = 0;
            s.pace_frames = 0;
        }
    }
    // A frame of more than 50 ms (a hitch): what in it took the time, for every such frame.
    if (s.frame_start.QuadPart != 0) {
        LARGE_INTEGER end, frequency;
        QueryPerformanceCounter(&end);
        QueryPerformanceFrequency(&frequency);
        const double ms = static_cast<double>(end.QuadPart - s.frame_start.QuadPart) * 1000.0 /
                          static_cast<double>(frequency.QuadPart);
        const double textures_ms = s.textures.Usage().upload_ms;
        const u32 programs = s.vertex_translated + s.pixel_translated + s.compute_translated;
        if (ms > static_cast<double>(Config::Get().gpu_hitch_ms) && s.frame > 1) {
            LOG_INFO(kLog, "frame %llu took %.0f ms: %.0f ms translating %u new program(s), %.0f ms making compute "
                           "pipelines on the game's thread, %.0f ms sending textures, %.0f ms waiting for the card; "
                           "%.1f ms finding written pages, %u batches, %u draws",
                     s.frame, ms, s.translate_ms - s.hitch_translate_ms, programs - s.hitch_programs,
                     s.compute_create_ms - s.hitch_compute_create_ms, textures_ms - s.hitch_textures_ms,
                     s.frame_submit_ms, s.frame_sync_ms, s.frame_submits, s.frame_draws);
            if (Config::Get().gpu_times) { // the same frame's parts (as the pace lines give them for 50 frames)
                const u64 ticks = __rdtsc() - s.frame_ticks_start;
                const auto part = [&](u64 t) {
                    return ticks != 0 ? static_cast<double>(t) * ms / static_cast<double>(ticks) : 0.0;
                };
                LOG_INFO(kLog, "frame %llu's parts: %.1f ms inside the game's submissions, %.1f ms the game's own; "
                               "draws %.1f ms (targets %.1f, asking for memory %.1f, vertex programs %.1f, pixel "
                               "programs %.1f [resources %.1f, setup and pictures %.1f, variant %.1f, texture slots "
                               "%.1f, samplers %.1f], pipelines %.1f, recording %.1f), dispatches %.1f ms",
                         s.frame, s.frame_inside_ms, ms - s.frame_inside_ms, part(s.part_ticks[7]),
                         part(s.part_ticks[0]), part(s.part_ticks[1]), part(s.part_ticks[2]), part(s.part_ticks[3]),
                         part(s.pixel_ticks[0]), part(s.pixel_ticks[1]), part(s.pixel_ticks[2]),
                         part(s.pixel_ticks[3]), part(s.pixel_ticks[4]), part(s.part_ticks[4]),
                         part(s.part_ticks[5]), part(s.part_ticks[6]));
                LOG_INFO(kLog, "frame %llu's kept translations: %u looked for, %.1f ms reading them", s.frame,
                         s.record_loads, part(s.record_load_ticks));
            }
            const Textures::Cache::Split& now = s.textures.Parts();
            const Textures::Cache::Split& was = s.hitch_split;
            LOG_INFO(kLog, "frame %llu's textures: %u new on the card %.1f ms (making their images %.1f ms), %u new "
                           "here %.1f ms, %u sent again %.1f ms, %u finished from the helpers %.1f ms; %u evictions "
                           "%.1f ms",
                     s.frame, now.card - was.card, now.card_ms - was.card_ms, now.image_ms - was.image_ms,
                     now.here - was.here, now.here_ms - was.here_ms, now.again - was.again,
                     now.again_ms - was.again_ms, now.finished - was.finished, now.finished_ms - was.finished_ms,
                     now.evictions - was.evictions, now.evict_ms - was.evict_ms);
        }
        s.hitch_split = s.textures.Parts();
        s.hitch_translate_ms = s.translate_ms;
        s.hitch_compute_create_ms = s.compute_create_ms;
        s.hitch_textures_ms = textures_ms;
        s.hitch_programs = programs;
    }
    QueryPerformanceCounter(&s.frame_start);
    if (s.inside_start.QuadPart != 0) { // the submission that carries the flip goes on in the next frame
        s.inside_start = s.frame_start;
    }
    s.frame_inside_ms = 0;
    s.frame_ticks_start = __rdtsc();
    s.timing = Config::Get().gpu_times && Config::Get().gpu_part_times;
    std::memset(s.part_ticks, 0, sizeof(s.part_ticks));
    std::memset(s.pixel_ticks, 0, sizeof(s.pixel_ticks));
    s.record_load_ticks = 0;
    s.record_loads = 0;
    WriteKeptUses(); // gpu_translation_preload: the translations first used in the frame, on the list
    WriteListed();   // the pipelines first met in the frame that no list held, on the player's list
    if (s.frame % 1800 == 0) {
        SaveDriverCacheLater(s); // the driver's pipeline cache, when pipelines were made since it was written
    }
    g_frame_layout_changes = g_frame_read_copies = 0;
    s.frame_submits = 0;
    s.frame_submit_ms = 0;
    std::memset(s.frame_wait_ms, 0, sizeof(s.frame_wait_ms));
    std::memset(s.frame_wait_count, 0, sizeof(s.frame_wait_count));
    s.pass_time.clear();
    for (std::vector<u32>& work : s.pass_work) {
        std::fill(work.begin(), work.end(), 0u); // the room stays
    }
    s.pass_scopes.clear();
    s.frame_card_ms = 0;
    s.frame_synced_pages = 0;
    s.frame_copied_back = 0;
    s.frame_write_conflicts = 0;
    s.frame_late = s.frame_late_met = s.frame_settles[0] = s.frame_settles[1] = 0;
    s.frame_card_copies = 0;
    s.frame_ahead = 0;
    s.batch_notes.clear();
    s.call_notes.clear();
    s.frame_sync_ms = 0;
    std::memset(s.flush_reasons, 0, sizeof(s.flush_reasons));
    if (s.first_scene_frame == 0 && s.frame_draws + s.frame_waiting != 0) {
        s.first_scene_frame = s.frame;
    }
    if (s.first_complete_frame == 0 && s.frame_draws != 0 && s.frame_waiting == 0) {
        s.first_complete_frame = s.frame;
        LOG_INFO(kLog, "frame %llu is the first with every pipeline ready (%u draws, %u left out); "
                       "the first draw came in frame %llu",
                 s.frame, s.frame_draws, left_out, s.first_scene_frame);
    }
    if (Config::Get().gpu_frame_at != 0 && s.timed_frame == 0 &&
        Log::Milliseconds() / 1000 >= Config::Get().gpu_frame_at) {
        s.timed_frame = s.frame + 1;
        LOG_INFO(kLog, "gpu_frame_at: second %u falls on frame %llu", Config::Get().gpu_frame_at,
                 s.timed_frame);
    }
    if (s.moment_frame == s.frame) { // F8: what this frame drew, while its counts are still here
        WriteMoment(s);
        s.moment_frame = 0;
    }
    s.frame += 1;
    if (Config::Get().moment_report) { // F8 since the last frame: the next frame is the one reported
        // moment_at (test runs): F8 by itself at that second, and once more moment_again seconds later.
        static u32 asked = 0;
        const u32 again = Config::Get().moment_again;
        if (Config::Get().moment_at != 0 && asked < (again != 0 ? 2u : 1u) &&
            Log::Milliseconds() / 1000 >= Config::Get().moment_at + asked * again) {
            ++asked;
            DebugMoment::Request();
        }
        const u32 marks = DebugMoment::Marks();
        if (marks != s.moment_marks) {
            s.moment_marks = marks;
            if (!MomentPicture(s) && !s.moment_due) { // not while the pictures of an earlier one are being kept
                s.moment_frame = s.moment_first = s.frame;
                if (Config::Get().moment_replay) {
                    // The frames right after the mark are also recorded whole (Replay), so that the
                    // mark can be played back without the game, with every tool, as often as needed:
                    // local\captures\replay-moments\moment-<date>-<time>-f<frame>. The eight newest stay.
                    SYSTEMTIME now;
                    GetLocalTime(&now);
                    wchar_t name[96];
                    std::swprintf(name, 96, L"moment-%04u%02u%02u-%02u%02u%02u-f%llu", now.wYear, now.wMonth, now.wDay,
                                  now.wHour, now.wMinute, now.wSecond, s.frame);
                    const std::filesystem::path home =
                        std::filesystem::path(Config::Get().root_dir) / L"local" / L"captures" / L"replay-moments";
                    std::thread([home] { // old ones go on another thread: deleting gigabytes takes a moment
                        std::error_code error;
                        std::vector<std::filesystem::path> kept;
                        for (const auto& entry : std::filesystem::directory_iterator(home, error)) {
                            if (entry.is_directory(error)) {
                                kept.push_back(entry.path());
                            }
                        }
                        std::sort(kept.begin(), kept.end()); // the names sort by date and time
                        for (size_t i = 0; i + 7 < kept.size(); ++i) {
                            std::filesystem::remove_all(kept[i], error);
                        }
                    }).detach();
                    Replay::Request((home / name).wstring(), 8);
                    LOG_INFO("moment", "the frames after this mark are recorded for replay in %ls\\%ls", home.c_str(), name);
                }
                s.moment_notes.clear();
                s.moment_draws.clear();
                s.moment_draws.reserve(4u << 20);
                s.moment_before_due = true; // at this frame's end: the frame before it is in the ring by then
            } else {
                LOG_INFO("moment", "F8 again while the pictures of the mark before it were still being kept: not a new mark");
            }
        }
    }
    s.shown = nullptr;
    s.last_colour = nullptr;
    if (s.frame_waiting >= 16 && s.waiting_frame_notes < 80) { // the frames with draws left out, one line each
        ++s.waiting_frame_notes;
        LOG_INFO(kLog, "frame %llu: %u draws drawn, %u left out (vertex program %u, pixel program %u, a texture's "
                       "pixels %u, pipeline %u)%s",
                 s.frame, s.frame_draws, s.frame_waiting, s.frame_waiting_cause[0], s.frame_waiting_cause[1],
                 s.frame_waiting_cause[2], s.frame_waiting_cause[3], s.hide_frame ? "; not shown" : "");
    }
    std::memset(s.frame_waiting_cause, 0, sizeof(s.frame_waiting_cause));
    s.frame_draws = s.frame_clears = s.frame_waiting = s.frame_no_vertex = s.frame_no_pixel = 0;
    s.frame_nothing = s.frame_other = s.frame_stand_in = 0;
    s.total_dispatches += s.frame_dispatches;
    s.frame_dispatches = s.frame_dispatches_left = 0;
    s.frame_compute_barriers = 0;
    s.frame_indirect = s.frame_indirect_left = 0;
}

// ---------------------------------------------------------------------------------------------
// Replay (src/core/replay.cpp): the renderer's own state at the start of a recording, and back.
// What the game's memory holds is the recorder's; this is what lives only here and on the card:
// the registers the command stream carries from one submission to the next, the memory look's
// heat, the global store, and every picture drawn on the card (they never reach the game's memory).
// ---------------------------------------------------------------------------------------------

namespace {

constexpr u32 kReplayStateVersion = 2; // 2: by_address and each picture's `written` (twelfth review, B2/R4)

// Bytes per texel of the formats pictures are drawn in; for depth pictures the depth part (the
// stencil part is one byte more). 0: not known, the picture's content is not kept.
u32 ReplayTexelBytes(VkFormat format) {
    switch (format) {
    case VK_FORMAT_R8_UNORM:
    case VK_FORMAT_R8_SNORM:
    case VK_FORMAT_R8_UINT:
    case VK_FORMAT_R8_SINT:
        return 1;
    case VK_FORMAT_R8G8_UNORM:
    case VK_FORMAT_R8G8_SNORM:
    case VK_FORMAT_R8G8_UINT:
    case VK_FORMAT_R16_UNORM:
    case VK_FORMAT_R16_SNORM:
    case VK_FORMAT_R16_UINT:
    case VK_FORMAT_R16_SINT:
    case VK_FORMAT_R16_SFLOAT:
    case VK_FORMAT_D16_UNORM:
        return 2;
    case VK_FORMAT_R8G8B8A8_UNORM:
    case VK_FORMAT_R8G8B8A8_SNORM:
    case VK_FORMAT_R8G8B8A8_UINT:
    case VK_FORMAT_R8G8B8A8_SRGB:
    case VK_FORMAT_B8G8R8A8_UNORM:
    case VK_FORMAT_B8G8R8A8_SRGB:
    case VK_FORMAT_R16G16_UNORM:
    case VK_FORMAT_R16G16_SNORM:
    case VK_FORMAT_R16G16_UINT:
    case VK_FORMAT_R16G16_SFLOAT:
    case VK_FORMAT_R32_UINT:
    case VK_FORMAT_R32_SINT:
    case VK_FORMAT_R32_SFLOAT:
    case VK_FORMAT_B10G11R11_UFLOAT_PACK32:
    case VK_FORMAT_E5B9G9R9_UFLOAT_PACK32:
    case VK_FORMAT_A2B10G10R10_UNORM_PACK32:
    case VK_FORMAT_A2R10G10B10_UNORM_PACK32:
    case VK_FORMAT_D32_SFLOAT:
    case VK_FORMAT_D32_SFLOAT_S8_UINT:
        return 4;
    case VK_FORMAT_R16G16B16A16_UNORM:
    case VK_FORMAT_R16G16B16A16_SNORM:
    case VK_FORMAT_R16G16B16A16_UINT:
    case VK_FORMAT_R16G16B16A16_SFLOAT:
    case VK_FORMAT_R32G32_UINT:
    case VK_FORMAT_R32G32_SFLOAT:
        return 8;
    case VK_FORMAT_R32G32B32A32_UINT:
    case VK_FORMAT_R32G32B32A32_SFLOAT:
        return 16;
    default:
        return 0;
    }
}

bool ReplayHasStencil(VkFormat format) { return format == VK_FORMAT_D32_SFLOAT_S8_UINT; }

// The copy regions of a whole picture (every level, every layer, each part of a depth picture)
// packed one after the other, each at a multiple of 16 bytes; returns the bytes needed.
u64 ReplayRegions(const Target& t, std::vector<VkBufferImageCopy>* regions) {
    const u32 texel = ReplayTexelBytes(t.format);
    u64 offset = 0;
    for (u32 level = 0; level < t.levels; ++level) {
        const u32 w = std::max(1u, t.width >> level), h = std::max(1u, t.height >> level);
        const auto add = [&](VkImageAspectFlags aspect, u32 bytes) {
            VkBufferImageCopy region{};
            region.bufferOffset = offset;
            region.imageSubresource = VkImageSubresourceLayers{aspect, level, 0, t.layers};
            region.imageExtent = VkExtent3D{w, h, 1};
            regions->push_back(region);
            offset += (static_cast<u64>(w) * h * t.layers * bytes + 15) & ~15ull;
        };
        if (!t.depth) {
            add(VK_IMAGE_ASPECT_COLOR_BIT, texel);
        } else {
            add(VK_IMAGE_ASPECT_DEPTH_BIT, texel);
            if (ReplayHasStencil(t.format)) {
                add(VK_IMAGE_ASPECT_STENCIL_BIT, 1);
            }
        }
    }
    return offset;
}

struct ReplayStaging {
    VkBuffer buffer = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    u8* data = nullptr;
};

bool MakeReplayStaging(State& s, u64 size, ReplayStaging* out) {
    const Graphics& g = *s.g;
    VkBufferCreateInfo info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    info.size = size != 0 ? size : 16;
    info.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    if (Vk::vkCreateBuffer(g.device, &info, nullptr, &out->buffer) != VK_SUCCESS) {
        return false;
    }
    VkMemoryRequirements needs{};
    Vk::vkGetBufferMemoryRequirements(g.device, out->buffer, &needs);
    VkMemoryAllocateInfo allocate{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    allocate.allocationSize = needs.size;
    constexpr VkMemoryPropertyFlags kSeen = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    allocate.memoryTypeIndex = MemoryType(g, needs.memoryTypeBits, kSeen | VK_MEMORY_PROPERTY_HOST_CACHED_BIT);
    if (allocate.memoryTypeIndex == ~0u) {
        allocate.memoryTypeIndex = MemoryType(g, needs.memoryTypeBits, kSeen);
    }
    void* data = nullptr;
    if (allocate.memoryTypeIndex == ~0u ||
        Vk::vkAllocateMemory(g.device, &allocate, nullptr, &out->memory) != VK_SUCCESS ||
        Vk::vkBindBufferMemory(g.device, out->buffer, out->memory, 0) != VK_SUCCESS ||
        Vk::vkMapMemory(g.device, out->memory, 0, VK_WHOLE_SIZE, 0, &data) != VK_SUCCESS) {
        return false;
    }
    out->data = static_cast<u8*>(data);
    return true;
}

void FreeReplayStaging(State& s, ReplayStaging& staging) {
    if (staging.buffer != VK_NULL_HANDLE) {
        Vk::vkDestroyBuffer(s.g->device, staging.buffer, nullptr);
    }
    if (staging.memory != VK_NULL_HANDLE) {
        Vk::vkFreeMemory(s.g->device, staging.memory, nullptr);
    }
    staging = ReplayStaging{};
}

// Runs one picture copy on the card and waits for it: into the staging buffer (`to_card` false)
// or from it; the picture is left in `layout` (UNDEFINED: the layout of the copy).
bool ReplayCopyPicture(State& s, Target& t, const ReplayStaging& staging, const std::vector<VkBufferImageCopy>& regions,
                       bool to_card, VkImageLayout layout) {
    VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    Vk::vkResetCommandBuffer(s.sync, 0);
    Vk::vkBeginCommandBuffer(s.sync, &begin);
    if (to_card) {
        MoveTo(s.sync, t, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, false);
        Vk::vkCmdCopyBufferToImage(s.sync, staging.buffer, t.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                                   static_cast<u32>(regions.size()), regions.data());
    } else {
        MoveTo(s.sync, t, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        Vk::vkCmdCopyImageToBuffer(s.sync, t.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, staging.buffer,
                                   static_cast<u32>(regions.size()), regions.data());
    }
    if (layout != VK_IMAGE_LAYOUT_UNDEFINED) {
        MoveTo(s.sync, t, layout);
    }
    Vk::vkEndCommandBuffer(s.sync);
    return SubmitAndWait(s, s.sync, nullptr);
}

template <typename T>
void ReplayPut(std::vector<u8>* out, const T& value) {
    const u8* bytes = reinterpret_cast<const u8*>(&value);
    out->insert(out->end(), bytes, bytes + sizeof(T));
}

void ReplayPutBytes(std::vector<u8>* out, const void* data, u64 size) {
    ReplayPut(out, size);
    const u8* bytes = static_cast<const u8*>(data);
    if (size != 0) {
        out->insert(out->end(), bytes, bytes + size);
    }
}

struct ReplayReader {
    const u8* at;
    const u8* end;
    bool failed = false;
    template <typename T>
    T Get() {
        T value{};
        if (static_cast<size_t>(end - at) < sizeof(T)) {
            failed = true;
            return value;
        }
        std::memcpy(&value, at, sizeof(T));
        at += sizeof(T);
        return value;
    }
    // A block written by ReplayPutBytes: where its bytes are, and how many.
    const u8* Bytes(u64* size) {
        *size = Get<u64>();
        if (failed || static_cast<u64>(end - at) < *size) {
            failed = true;
            *size = 0;
            return nullptr;
        }
        const u8* bytes = at;
        at += *size;
        return bytes;
    }
};

} // namespace

bool SaveReplayState(std::vector<u8>* out, std::string* error) {
    State& s = GetState();
    if (!s.enabled || s.broken || s.recording || s.memory == VK_NULL_HANDLE) {
        *error = "the GPU view is not running, or a batch is still being recorded";
        return false;
    }
    ReplayPut(out, kReplayStateVersion);
    ReplayPut(out, s.frame);
    ReplayPut(out, s.memory_base);
    ReplayPut(out, s.memory_size);
    ReplayPutBytes(out, s.sh, sizeof(s.sh));
    ReplayPutBytes(out, s.ctx, sizeof(s.ctx));
    ReplayPutBytes(out, s.uconfig, sizeof(s.uconfig));
    ReplayPut(out, static_cast<u32>(s.queue_sh.size()));
    for (const auto& [queue, registers] : s.queue_sh) {
        ReplayPut(out, queue);
        ReplayPutBytes(out, registers.get(), 4ull * kSpaceSize);
    }
    ReplayPut(out, s.index_type);
    ReplayPut(out, s.instances);
    ReplayPut(out, s.indirect_base);
    ReplayPut(out, s.index_base);
    ReplayPut(out, s.index_max);
    ReplayPutBytes(out, s.chunk_heat.data(), 2ull * s.chunk_heat.size());
    ReplayPutBytes(out, s.chunk_written.data(), 8ull * s.chunk_written.size());
    ReplayPutBytes(out, s.hot_runs.data(), sizeof(std::pair<u64, u64>) * s.hot_runs.size());
    ReplayPutBytes(out, s.global_store, 4ull * Gcn::kGlobalStoreWords);
    u32 pictures = 0, unknown = 0;
    u64 picture_bytes = 0;
    for (const Target& t : s.targets) {
        pictures += t.image != VK_NULL_HANDLE && !t.retired ? 1 : 0;
    }
    ReplayPut(out, pictures);
    for (Target& t : s.targets) {
        if (t.image == VK_NULL_HANDLE || t.retired) {
            continue;
        }
        ReplayPut(out, t.address);
        ReplayPut(out, t.stencil_address);
        ReplayPut(out, t.width);
        ReplayPut(out, t.height);
        ReplayPut(out, t.layers);
        ReplayPut(out, t.levels);
        ReplayPut(out, static_cast<u8>(t.depth));
        ReplayPut(out, static_cast<u8>(t.general));
        ReplayPut(out, t.swap);
        ReplayPut(out, t.format);
        ReplayPut(out, t.layout);
        ReplayPut(out, t.written);
        const bool keep = !t.fresh && ReplayTexelBytes(t.format) != 0;
        unknown += !t.fresh && !keep ? 1 : 0;
        ReplayPut(out, static_cast<u8>(t.fresh ? 1 : keep ? 0 : 2)); // 2: drawn, content not kept
        if (!keep) {
            continue;
        }
        std::vector<VkBufferImageCopy> regions;
        const u64 bytes = ReplayRegions(t, &regions);
        ReplayStaging staging;
        if (!MakeReplayStaging(s, bytes, &staging) || !ReplayCopyPicture(s, t, staging, regions, false, t.layout)) {
            FreeReplayStaging(s, staging);
            *error = "a picture could not be read back from the card";
            return false;
        }
        ReplayPutBytes(out, staging.data, bytes);
        picture_bytes += bytes;
        FreeReplayStaging(s, staging);
    }
    // Where each picture is found (its address, its stencil's, the addresses of its layers), in
    // the order of the lists, as numbers of the pictures above.
    std::unordered_map<const Target*, u32> number;
    u32 next = 0;
    for (const Target& t : s.targets) {
        if (t.image != VK_NULL_HANDLE && !t.retired) {
            number[&t] = next++;
        }
    }
    ReplayPut(out, s.draw_counter);
    ReplayPut(out, static_cast<u64>(s.by_address.size()));
    for (const auto& [address, list] : s.by_address) {
        ReplayPut(out, address);
        u32 kept = 0;
        for (const Target* t : list) {
            kept += number.count(t) != 0 ? 1 : 0;
        }
        ReplayPut(out, kept);
        for (const Target* t : list) {
            if (const auto at = number.find(t); at != number.end()) {
                ReplayPut(out, at->second);
            }
        }
    }
    LOG_INFO(kLog, "replay: the renderer's state at frame %llu kept: %u pictures (%llu MiB), %u of them in a format "
                   "whose content is not kept",
             s.frame, pictures, picture_bytes >> 20, unknown);
    return true;
}

bool LoadReplayState(const u8* data, size_t size, std::string* error) {
    State& s = GetState();
    if (!Enabled() || s.broken || !EnsureMemory(s)) {
        *error = "the GPU view could not start, or the game's memory could not be handed to the card";
        return false;
    }
    ReplayReader r{data, data + size};
    if (r.Get<u32>() != kReplayStateVersion) {
        *error = "the recording's renderer state is of another version";
        return false;
    }
    s.frame = r.Get<u64>();
    const u64 memory_base = r.Get<u64>(), memory_size = r.Get<u64>();
    if (memory_base != s.memory_base || memory_size != s.memory_size) {
        *error = "the card sees another range of the game's memory than when it was recorded";
        return false;
    }
    const auto take = [&](void* to, u64 wanted) {
        u64 got = 0;
        const u8* bytes = r.Bytes(&got);
        if (got != wanted) {
            r.failed = true;
            return;
        }
        if (got != 0) {
            std::memcpy(to, bytes, got);
        }
    };
    take(s.sh, sizeof(s.sh));
    take(s.ctx, sizeof(s.ctx));
    take(s.uconfig, sizeof(s.uconfig));
    const u32 queues = r.Get<u32>();
    s.queue_sh.clear();
    for (u32 q = 0; q < queues && !r.failed; ++q) {
        const u32 queue = r.Get<u32>();
        auto registers = std::make_unique<u32[]>(kSpaceSize);
        take(registers.get(), 4ull * kSpaceSize);
        s.queue_sh[queue] = std::move(registers);
    }
    s.index_type = r.Get<u32>();
    s.instances = r.Get<u32>();
    s.indirect_base = r.Get<u64>();
    s.index_base = r.Get<u64>();
    s.index_max = r.Get<u32>();
    take(s.chunk_heat.data(), 2ull * s.chunk_heat.size());
    take(s.chunk_written.data(), 8ull * s.chunk_written.size());
    u64 run_bytes = 0;
    const u8* runs = r.Bytes(&run_bytes);
    s.hot_runs.resize(run_bytes / sizeof(std::pair<u64, u64>));
    if (Config::Get().gpu_times) {
        // The saved runs do not say which intervening chunks were hot when they were built.
        s.sync_look_pace.hot_gaps_known = false;
        s.sync_look_pace.owned_pages.clear();
        s.sync_look_pace.pages.clear();
    }
    if (run_bytes != 0) {
        std::memcpy(s.hot_runs.data(), runs, run_bytes);
    }
    take(s.global_store, 4ull * Gcn::kGlobalStoreWords);
    const u32 pictures = r.Get<u32>();
    u64 picture_bytes = 0;
    std::vector<Target*> loaded;
    for (u32 n = 0; n < pictures && !r.failed; ++n) {
        Target& t = s.targets.emplace_back();
        t.address = r.Get<u64>();
        t.stencil_address = r.Get<u64>();
        t.width = r.Get<u32>();
        t.height = r.Get<u32>();
        t.layers = r.Get<u32>();
        t.levels = r.Get<u32>();
        t.depth = r.Get<u8>() != 0;
        t.general = r.Get<u8>() != 0;
        t.swap = r.Get<u32>();
        t.format = r.Get<VkFormat>();
        const VkImageLayout layout = r.Get<VkImageLayout>();
        t.written = r.Get<u64>();
        const u8 content = r.Get<u8>();
        if (r.failed || !CreateTargetImage(s, &t)) {
            *error = "a picture of the recording could not be made on the card";
            return false;
        }
        loaded.push_back(&t);
        ++s.target_changes;
        t.fresh = content != 0; // 1: nothing drawn live; 2: drawn live, its content not kept (starts as zero)
        if (content != 0) {
            continue;
        }
        std::vector<VkBufferImageCopy> regions;
        const u64 bytes = ReplayRegions(t, &regions);
        u64 got = 0;
        const u8* pixels = r.Bytes(&got);
        ReplayStaging staging;
        if (got != bytes || !MakeReplayStaging(s, bytes, &staging)) {
            FreeReplayStaging(s, staging);
            *error = "a picture of the recording does not fit its shape";
            return false;
        }
        std::memcpy(staging.data, pixels, bytes);
        const bool copied = ReplayCopyPicture(s, t, staging, regions, true, layout);
        FreeReplayStaging(s, staging);
        if (!copied) {
            *error = "a picture of the recording could not be put on the card";
            return false;
        }
        picture_bytes += bytes;
    }
    s.draw_counter = r.Get<u64>();
    const u64 places = r.Get<u64>();
    for (u64 n = 0; n < places && !r.failed; ++n) {
        const u64 address = r.Get<u64>();
        const u32 count = r.Get<u32>();
        std::vector<Target*>& list = s.by_address[address];
        for (u32 k = 0; k < count && !r.failed; ++k) {
            const u32 index = r.Get<u32>();
            if (index >= loaded.size()) {
                r.failed = true;
                break;
            }
            Target* target = loaded[index];
            // Older recordings may list the same stencil picture more than once.
            if (target->depth && address != target->address &&
                std::find(list.begin(), list.end(), target) != list.end()) {
                continue;
            }
            list.push_back(target);
        }
    }
    if (r.failed) {
        *error = "the recording's renderer state is cut short";
        return false;
    }
    LOG_INFO(kLog, "replay: the renderer's state of frame %llu put back: %u pictures (%llu MiB)", s.frame, pictures,
             picture_bytes >> 20);
    return true;
}

u64 CurrentFrame() { return GetState().frame; }

} // namespace Gpu::Renderer
