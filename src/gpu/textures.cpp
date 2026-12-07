// SPDX-License-Identifier: GPL-3.0-or-later
#include "gpu/textures.h"

#include <algorithm>
#include <atomic>
#include <unordered_set>
#include <bit>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <tuple>
#include <string>
#include <vector>

#include <filesystem>

#include "base/log.h"
#include "base/png.h"
#include "base/png_read.h"
#include "core/debug_moment.h"
#include "core/runtime.h"
#include "gpu/bc_decode.h"
#include "gpu/prompt_pictures.h"
#include "gpu/timing_limits.h"
#include "host/gamepad.h"
#include "kernel/memory.h"

// Facts this file rests on (the PS4's GPU; the address arithmetic is AMD's published scheme for
// this GPU family):
//
// * Texture descriptor, eight words:
//     word 0, and bits 0..5 of word 1: the address divided by 256
//     word 1: bits 20..25 data format, bits 26..29 number format
//     word 2: bits 0..13 width - 1, bits 14..27 height - 1
//     word 3: bits 0..11 what x, y, z, w receive (three bits each: 0 = zero, 1 = one, 4..7 = the
//             texture's first..fourth component), bits 12..15 first level shown, bits 16..19 last
//             level, bits 20..24 arrangement ("tile mode"), bit 25 sizes padded to powers of
//             two, bits 28..31 type (8 = one-dimensional, 9 = two-dimensional, 11 = cube,
//             13 = layers of two-dimensional pictures)
//     word 4: bits 0..12 depth - 1, bits 13..26 row length - 1 (pixels of level 0's rows in memory)
//     word 5: bits 0..12 first layer shown, bits 13..25 last layer
// * Layers. A cube map has six (+x, -x, +y, -y, +z, -z); a cube texture may hold several cubes one
//   after the other (word 4's depth field is their number - 1). In memory each level holds all its
//   layers one after the other; a cube or a stack of layers whose sizes are padded to powers
//   of two stores a power-of-two number of layers in every level (eight for one cube, sixteen
//   for a stack of ten: the layer count is padded too, and the layers past the last are filler).
// * Data formats: 1 = 8 bits, 2 = 16, 3 = 8+8, 4 = 32, 5 = 16+16, 7 = 11+11+10 floats,
//   9 = 2+10+10+10, 10 = 8x4, 11 = 32+32, 12 = 16x4, 14 = 32x4, 35..41 = BC1..BC7 (4x4 pixel
//   blocks of 8 bytes for BC1 and BC4, 16 bytes for the others).
//   Number formats: 0 unsigned normalised, 1 signed normalised, 7 float, 9 sRGB.
// * Arrangements. 8: rows one after the other. 13 ("1D thin"): the picture is cut into tiles of
//   8x8 elements (pixels, or blocks for BC formats), the tiles follow one another row by row,
//   and inside a tile the 64 elements are stored in the order x0 y0 x1 y1 x2 y2 (the bits of the
//   element's place in the tile, interleaved, x's bit lowest).
// * A level's elements are w x h rounded up: to whole tiles for arrangement 13 (and then the row
//   is widened by a tile at a time until the level's size is a multiple of 256 bytes); for
//   arrangement 8 the row is rounded to max(8, 64 / element bytes) elements and widened until the
//   level holds a multiple of max(64, 256 / element bytes) elements. Levels follow one another.
// * Sampler descriptor, four words:
//     word 0: bits 0..2, 3..5, 6..8 what happens outside 0..1 along x, y, z (0 repeat, 1 mirror,
//             2 clamp to the edge, 3 mirror once, 4..7 border variants), bits 9..11 anisotropy
//             (1 << n samples), bits 12..14 depth comparison
//     word 1: bits 0..11 lowest level, bits 12..23 highest level (both in 1/256)
//     word 2: bits 0..13 level bias (signed, in 1/256), bits 20..21 magnifying filter and
//             22..23 minifying filter (0 nearest, 1 linear, 2 and 3 the same with anisotropy),
//             bits 26..27 filter between levels (0 none, 1 nearest, 2 linear)
namespace Gpu::Textures {
namespace {

constexpr const char* kLog = "gpu.texture";

// The hands the pictures of the controls are for (Host::Gamepad::Family), as kept in the entries.
constexpr u8 kKeyboardFamily = static_cast<u8>(Host::Gamepad::Family::kKeyboardMouse);
constexpr u8 kSonyFamily = static_cast<u8>(Host::Gamepad::Family::kSony);
constexpr u8 kXboxFamily = static_cast<u8>(Host::Gamepad::Family::kXbox);
constexpr u32 kTypeOneDimensional = 8;
constexpr u32 kTypeTwoDimensional = 9;
constexpr u32 kTypeVolume = 10;
constexpr u32 kTypeCube = 11;
constexpr u32 kTypeLineLayers = 12; // layers of one-dimensional pictures
constexpr u32 kTypeLayers = 13;
constexpr u32 kArrangeRows = 8;
constexpr u32 kArrangeTiles = 13;
constexpr u64 kLargestTexture = 256ull << 20;
constexpr u32 kMarkPhases = Cache::kMarkPhases;

struct Description {
    u64 address = 0;
    u32 data_format = 0, number_format = 0;
    u32 width = 0, height = 0, row_length = 0;
    u32 first_level = 0, levels = 0;
    u32 arrangement = 0, type = 0;
    bool padded = false;
    u32 select[4] = {};
    u32 first_layer = 0, layers = 1; // shown
    u32 stored_layers = 1;
    u32 depth = 1; // volumes: slices of the first level; each level has half the one before
};

Description Describe(const Gcn::TextureWords& t) {
    Description d;
    d.address = (static_cast<u64>(t.w[0]) | (static_cast<u64>(t.w[1] & 0x3F) << 32)) << 8;
    d.data_format = (t.w[1] >> 20) & 0x3F;
    d.number_format = (t.w[1] >> 26) & 0xF;
    d.width = (t.w[2] & 0x3FFF) + 1;
    d.height = ((t.w[2] >> 14) & 0x3FFF) + 1;
    for (u32 i = 0; i < 4; ++i) {
        d.select[i] = (t.w[3] >> (3 * i)) & 7;
    }
    d.first_level = (t.w[3] >> 12) & 0xF;
    d.levels = ((t.w[3] >> 16) & 0xF) + 1;
    d.arrangement = (t.w[3] >> 20) & 0x1F;
    d.padded = ((t.w[3] >> 25) & 1) != 0;
    d.type = (t.w[3] >> 28) & 0xF;
    d.row_length = ((t.w[4] >> 13) & 0x3FFF) + 1;
    if (d.type == kTypeVolume) {
        d.depth = (t.w[4] & 0x1FFF) + 1;
    } else if (d.type == kTypeCube) {
        // Word 4's depth field counts whole cubes here: an array of cubes has six layers for each.
        const u32 cubes = (t.w[4] & 0x1FFF) + 1;
        d.layers = d.stored_layers = 6 * cubes;
    } else if (d.type == kTypeLayers || d.type == kTypeLineLayers) {
        const u32 first = t.w[5] & 0x1FFF, last = (t.w[5] >> 13) & 0x1FFF;
        d.first_layer = first;
        d.layers = last >= first ? last - first + 1 : 1;
        d.stored_layers = (t.w[4] & 0x1FFF) + 1 > last + 1 ? (t.w[4] & 0x1FFF) + 1 : last + 1;
    }
    return d;
}

struct Layout {
    VkFormat format = VK_FORMAT_UNDEFINED;
    u32 element_bytes = 0;
    bool blocks = false; // elements are 4x4 pixel blocks
    // Number format 10 ("unsigned biased normalised"): an unsigned number read as -1..1 (twice the
    // 0..1 reading, less one; the legacy build converts it the same way). The card has no such
    // format: the values are made signed when sent (MakeSigned) and read through the SNORM one.
    bool biased = false;
};

Layout LayoutOf(u32 data_format, u32 number_format) {
    const bool biased = number_format == 10;
    const bool is_signed = number_format == 1 || biased, is_float = number_format == 7, srgb = number_format == 9;
    if (number_format != 0 && !is_signed && !is_float && !srgb) {
        return {}; // integer and scaled formats: not read as floats
    }
    if (biased) {
        Layout layout;
        switch (data_format) {
        case 1: layout = {VK_FORMAT_R8_SNORM, 1, false}; break;
        case 2: layout = {VK_FORMAT_R16_SNORM, 2, false}; break;
        case 3: layout = {VK_FORMAT_R8G8_SNORM, 2, false}; break;
        case 5: layout = {VK_FORMAT_R16G16_SNORM, 4, false}; break;
        case 10: layout = {VK_FORMAT_R8G8B8A8_SNORM, 4, false}; break;
        case 12: layout = {VK_FORMAT_R16G16B16A16_SNORM, 8, false}; break;
        default: return {};
        }
        layout.biased = true;
        return layout;
    }
    switch (data_format) {
    case 1: return {is_signed ? VK_FORMAT_R8_SNORM : VK_FORMAT_R8_UNORM, 1, false};
    case 2: return {is_float ? VK_FORMAT_R16_SFLOAT : is_signed ? VK_FORMAT_R16_SNORM : VK_FORMAT_R16_UNORM, 2, false};
    case 3: return {is_signed ? VK_FORMAT_R8G8_SNORM : VK_FORMAT_R8G8_UNORM, 2, false};
    case 4: return is_float ? Layout{VK_FORMAT_R32_SFLOAT, 4, false} : Layout{};
    case 5: return {is_float ? VK_FORMAT_R16G16_SFLOAT : is_signed ? VK_FORMAT_R16G16_SNORM : VK_FORMAT_R16G16_UNORM, 4, false};
    case 7: return {VK_FORMAT_B10G11R11_UFLOAT_PACK32, 4, false};
    case 9: return {VK_FORMAT_A2B10G10R10_UNORM_PACK32, 4, false};
    case 10: return {srgb ? VK_FORMAT_R8G8B8A8_SRGB : is_signed ? VK_FORMAT_R8G8B8A8_SNORM : VK_FORMAT_R8G8B8A8_UNORM, 4, false};
    case 11: return is_float ? Layout{VK_FORMAT_R32G32_SFLOAT, 8, false} : Layout{};
    case 12: return {is_float ? VK_FORMAT_R16G16B16A16_SFLOAT : is_signed ? VK_FORMAT_R16G16B16A16_SNORM : VK_FORMAT_R16G16B16A16_UNORM, 8, false};
    case 14: return is_float ? Layout{VK_FORMAT_R32G32B32A32_SFLOAT, 16, false} : Layout{};
    case 35: return {srgb ? VK_FORMAT_BC1_RGBA_SRGB_BLOCK : VK_FORMAT_BC1_RGBA_UNORM_BLOCK, 8, true};
    case 36: return {srgb ? VK_FORMAT_BC2_SRGB_BLOCK : VK_FORMAT_BC2_UNORM_BLOCK, 16, true};
    case 37: return {srgb ? VK_FORMAT_BC3_SRGB_BLOCK : VK_FORMAT_BC3_UNORM_BLOCK, 16, true};
    case 38: return {is_signed ? VK_FORMAT_BC4_SNORM_BLOCK : VK_FORMAT_BC4_UNORM_BLOCK, 8, true};
    case 39: return {is_signed ? VK_FORMAT_BC5_SNORM_BLOCK : VK_FORMAT_BC5_UNORM_BLOCK, 16, true};
    case 40: return {is_signed ? VK_FORMAT_BC6H_SFLOAT_BLOCK : VK_FORMAT_BC6H_UFLOAT_BLOCK, 16, true};
    case 41: return {srgb ? VK_FORMAT_BC7_SRGB_BLOCK : VK_FORMAT_BC7_UNORM_BLOCK, 16, true};
    default: return {};
    }
}

// One detail level as it lies in the game's memory.
struct Level {
    u32 width = 0, height = 0;  // pixels
    u32 columns = 0, rows = 0;  // elements that matter
    u32 stored_columns = 0;     // elements in a stored row
    u64 offset = 0, size = 0;   // bytes, from the texture's address; the size is one layer's
};

std::vector<Level> LevelsOf(const Description& d, const Layout& layout) {
    std::vector<Level> levels(d.levels);
    u64 offset = 0;
    for (u32 n = 0; n < d.levels; ++n) {
        Level& level = levels[n];
        level.width = d.width >> n != 0 ? d.width >> n : 1;
        level.height = d.height >> n != 0 ? d.height >> n : 1;
        u32 stored_width = d.row_length >> n, stored_height = d.height >> n;
        if (layout.blocks) {
            level.columns = (level.width + 3) / 4;
            level.rows = (level.height + 3) / 4;
            stored_width = (stored_width + 3) / 4;
            stored_height = (stored_height + 3) / 4;
        } else {
            level.columns = level.width;
            level.rows = level.height;
        }
        stored_width = stored_width != 0 ? stored_width : 1;
        stored_height = stored_height != 0 ? stored_height : 1;
        if (d.padded) {
            stored_width = std::bit_ceil(stored_width);
            stored_height = std::bit_ceil(stored_height);
        }
        if (d.arrangement == kArrangeTiles) {
            stored_width = (stored_width + 7) & ~7u;
            stored_height = (stored_height + 7) & ~7u;
            while ((static_cast<u64>(stored_width) * stored_height * layout.element_bytes) % 256 != 0) {
                stored_width += 8;
            }
        } else {
            const u32 row_step = 64 / layout.element_bytes > 8 ? 64 / layout.element_bytes : 8;
            const u32 level_step = 256 / layout.element_bytes > 64 ? 256 / layout.element_bytes : 64;
            stored_width = (stored_width + row_step - 1) / row_step * row_step;
            while ((static_cast<u64>(stored_width) * stored_height) % level_step != 0) {
                stored_width += row_step;
            }
        }
        level.stored_columns = stored_width;
        level.offset = offset;
        level.size = static_cast<u64>(stored_width) * stored_height * layout.element_bytes;
        // A padded cube texture keeps a power-of-two number of faces at every level, the first
        // one too (8 for one cube): the faces past the last are filler.
        u32 stored_layers = d.type == kTypeCube && d.padded
                                ? std::bit_ceil(d.stored_layers)
                                : d.stored_layers;
        if ((d.type == kTypeLayers || d.type == kTypeLineLayers) && d.padded) {
            stored_layers = std::bit_ceil(d.stored_layers); // a padded stack: as the cubes above
        }
        if (d.type == kTypeVolume) { // a level's slices lie one after the other, like layers
            stored_layers = d.depth >> n != 0 ? d.depth >> n : 1;
            stored_layers = d.padded ? std::bit_ceil(stored_layers) : stored_layers;
        }
        offset += level.size * stored_layers;
    }
    return levels;
}

bool Readable(u64 address, u64 size) {
    return Kernel::Memory::Readable(address, size);
}

// A number that changes when a texture's bytes in the game's memory change. Reading them all
// every frame would cost too much: it is made from 64 eight-byte samples spread evenly over the
// bytes, at places that depend on `phase` (the cache keeps one number per phase and looks at
// another phase each frame, so more places get looked at over a few frames). A change that
// misses every sample of every phase goes unnoticed.
u64 Fingerprint(u64 address, u64 bytes, u32 phase) {
    u64 mark = 0x9E3779B97F4A7C15ull ^ bytes;
    const auto mix = [&mark](u64 word) {
        mark = (mark ^ word) * 0x100000001B3ull;
        mark ^= mark >> 29;
    };
    if (bytes < 8 * 64 * kMarkPhases) { // small: every byte, whatever the phase
        u64 word = 0;
        for (u64 at = 0; at < bytes; at += 8) {
            std::memcpy(&word, reinterpret_cast<const void*>(address + at), bytes - at < 8 ? bytes - at : 8);
            mix(word);
        }
        return mark;
    }
    const u64 step = bytes / 64;
    const u64 start = (step * phase / kMarkPhases) & ~7ull;
    for (u64 i = 0; i < 64; ++i) {
        u64 word;
        std::memcpy(&word, reinterpret_cast<const void*>(address + start + step * i), 8);
        mix(word);
    }
    return mark;
}

// Where element (x, y) of a tile-arranged level sits, in elements from the level's start.
u64 TileIndex(u32 x, u32 y, u32 stored_columns) {
    const u32 tile = (y / 8) * (stored_columns / 8) + x / 8;
    const u32 inside = (x & 1) | ((y & 1) << 1) | ((x & 2) << 1) | ((y & 2) << 2) | ((x & 4) << 2) |
                       ((y & 4) << 3);
    return static_cast<u64>(tile) * 64 + inside;
}

// The place in its tile of each of a tile's 64 elements, in the order they lie in memory (the
// inverse of TileIndex's): x in bits 0..2, y in bits 3..5.
constexpr std::array<u8, 64> kTileOrder = [] {
    std::array<u8, 64> order{};
    for (u32 i = 0; i < 64; ++i) {
        const u32 x = (i & 1) | ((i >> 1) & 2) | ((i >> 2) & 4);
        const u32 y = ((i >> 1) & 1) | ((i >> 2) & 2) | ((i >> 3) & 4);
        order[i] = static_cast<u8>(x | (y << 3));
    }
    return order;
}();

// A tile-arranged level in plain row order, tile by tile in the order the tiles lie in memory,
// with copies of one element's fixed size.
template <typename Element>
void StraightenTiles(const u8* in, const Level& level, u8* out) {
    const u32 tiles_across = level.stored_columns / 8;
    for (u32 ty = 0; ty * 8 < level.rows; ++ty) {
        for (u32 tx = 0; tx * 8 < level.columns; ++tx) {
            const u8* tile = in + (static_cast<u64>(ty) * tiles_across + tx) * 64 * sizeof(Element);
            const bool whole = tx * 8 + 8 <= level.columns && ty * 8 + 8 <= level.rows;
            for (u32 i = 0; i < 64; ++i) {
                const u32 x = tx * 8 + (kTileOrder[i] & 7), y = ty * 8 + (kTileOrder[i] >> 3);
                if (whole || (x < level.columns && y < level.rows)) {
                    std::memcpy(out + (static_cast<u64>(y) * level.columns + x) * sizeof(Element),
                                tile + i * sizeof(Element), sizeof(Element));
                }
            }
        }
    }
}

// Copies a level into plain row order.
void Straighten(const Description& d, const Layout& layout, const Level& level, u32 layer, u8* out) {
    const u8* in = reinterpret_cast<const u8*>(d.address + level.offset + level.size * layer);
    const u32 size = layout.element_bytes;
    if (d.arrangement != kArrangeTiles) {
        for (u32 y = 0; y < level.rows; ++y) {
            std::memcpy(out + static_cast<u64>(y) * level.columns * size,
                        in + static_cast<u64>(y) * level.stored_columns * size,
                        static_cast<u64>(level.columns) * size);
        }
        return;
    }
    struct Sixteen {
        u64 low, high;
    };
    switch (size) {
    case 1: StraightenTiles<u8>(in, level, out); return;
    case 2: StraightenTiles<u16>(in, level, out); return;
    case 4: StraightenTiles<u32>(in, level, out); return;
    case 8: StraightenTiles<u64>(in, level, out); return;
    case 16: StraightenTiles<Sixteen>(in, level, out); return;
    default: break;
    }
    for (u32 y = 0; y < level.rows; ++y) {
        u8* row = out + static_cast<u64>(y) * level.columns * size;
        for (u32 x = 0; x < level.columns; ++x) {
            std::memcpy(row + static_cast<u64>(x) * size, in + TileIndex(x, y, level.stored_columns) * size, size);
        }
    }
}

VkComponentSwizzle Component(u32 select) {
    switch (select) {
    case 1: return VK_COMPONENT_SWIZZLE_ONE;
    case 4: return VK_COMPONENT_SWIZZLE_R;
    case 5: return VK_COMPONENT_SWIZZLE_G;
    case 6: return VK_COMPONENT_SWIZZLE_B;
    case 7: return VK_COMPONENT_SWIZZLE_A;
    default: return VK_COMPONENT_SWIZZLE_ZERO;
    }
}

u32 MemoryType(const Host::Presenter::Graphics& g, u32 allowed, VkMemoryPropertyFlags wanted) {
    for (u32 i = 0; i < g.memory.memoryTypeCount; ++i) {
        if (((allowed >> i) & 1) != 0 && (g.memory.memoryTypes[i].propertyFlags & wanted) == wanted) {
            return i;
        }
    }
    return ~0u;
}

// gpu_texture_blocks: the card memory under texture images is taken from large blocks kept for
// them. Asking the driver for memory goes into the kernel; done for every new texture it cost
// about 0.1 ms each, and the first look in a new direction brings 24 to 64 new textures in one
// frame (20/11/2026, the camera turning in the city: 5.6 ms of a 34 ms frame). A block is cut into
// pieces at the alignment each image asks for; a piece given back joins the free space around it.
// An image larger than kLargePiece, or one no block has room for, gets memory of its own as before.
// Only images with the optimal tiling live in these blocks, so linear and optimal resources never
// share one (bufferImageGranularity does not come in). Empty blocks are kept for later textures.
namespace {
constexpr u64 kBlockBytes = 256ull << 20;
constexpr u64 kLargePiece = 64ull << 20;
constexpr size_t kMostBlocks = 16; // 4 GiB; past that, memory of its own

struct Block {
    VkDeviceMemory memory = VK_NULL_HANDLE;
    u32 type = 0;
    std::map<u64, u64> free; // start -> length of each free run, in order
};

struct Blocks {
    std::mutex mutex;
    std::vector<Block> list;
};

// Card memory the textures hold: whole blocks (kept once made) and memory of their own.
std::atomic<u64> g_card_bytes{0};

Blocks& TheBlocks() {
    static Blocks blocks;
    return blocks;
}

// A piece of `size` bytes at `alignment` from block `n`, or false when it has no run long enough.
bool CutPiece(Block& block, u64 size, u64 alignment, u64* at) {
    for (auto run = block.free.begin(); run != block.free.end(); ++run) {
        const u64 start = run->first, end = run->first + run->second;
        const u64 aligned = (start + alignment - 1) / alignment * alignment;
        if (aligned + size > end) {
            continue;
        }
        block.free.erase(run);
        if (aligned > start) {
            block.free[start] = aligned - start;
        }
        if (aligned + size < end) {
            block.free[aligned + size] = end - (aligned + size);
        }
        *at = aligned;
        return true;
    }
    return false;
}
} // namespace

// The memory under `image`, bound to it: a piece of a block, or memory of its own. False: none.
bool TakeMemory(const Host::Presenter::Graphics& g, VkImage image, MemoryPiece* piece) {
    VkMemoryRequirements needs{};
    Vk::vkGetImageMemoryRequirements(g.device, image, &needs);
    const u32 type = MemoryType(g, needs.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (type == ~0u) {
        return false;
    }
    if (Config::Get().gpu_texture_blocks && needs.size <= kLargePiece) {
        Blocks& blocks = TheBlocks();
        std::lock_guard guard(blocks.mutex);
        for (u32 attempt = 0; attempt < 2; ++attempt) {
            for (size_t n = 0; n < blocks.list.size(); ++n) {
                Block& block = blocks.list[n];
                u64 at = 0;
                if (block.type != type || !CutPiece(block, needs.size, std::max<u64>(needs.alignment, 1), &at)) {
                    continue;
                }
                if (Vk::vkBindImageMemory(g.device, image, block.memory, at) != VK_SUCCESS) {
                    block.free[at] = needs.size; // back as it was cut (joined again at the next give-back)
                    return false;
                }
                *piece = MemoryPiece{block.memory, at, needs.size, static_cast<s32>(n)};
                return true;
            }
            if (attempt != 0 || blocks.list.size() >= kMostBlocks) {
                break;
            }
            VkMemoryAllocateInfo allocate{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
            allocate.allocationSize = kBlockBytes;
            allocate.memoryTypeIndex = type;
            Block block;
            block.type = type;
            if (Vk::vkAllocateMemory(g.device, &allocate, nullptr, &block.memory) != VK_SUCCESS) {
                break; // no room on the card for a whole block: memory of its own below
            }
            block.free[0] = kBlockBytes;
            blocks.list.push_back(std::move(block));
            g_card_bytes += kBlockBytes;
            LOG_INFO(kLog, "texture memory: block %zu of %llu MiB made (memory type %u)", blocks.list.size(),
                     kBlockBytes >> 20, type);
        }
    }
    VkMemoryAllocateInfo allocate{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    allocate.allocationSize = needs.size;
    allocate.memoryTypeIndex = type;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    if (Vk::vkAllocateMemory(g.device, &allocate, nullptr, &memory) != VK_SUCCESS) {
        return false;
    }
    if (Vk::vkBindImageMemory(g.device, image, memory, 0) != VK_SUCCESS) {
        Vk::vkFreeMemory(g.device, memory, nullptr);
        return false;
    }
    g_card_bytes += needs.size;
    *piece = MemoryPiece{memory, 0, needs.size, -1};
    return true;
}

// Gives the memory under an image that is gone (or was never made) back.
void GiveBackMemory(const Host::Presenter::Graphics& g, MemoryPiece& piece) {
    if (piece.memory == VK_NULL_HANDLE) {
        return;
    }
    if (piece.block < 0) {
        Vk::vkFreeMemory(g.device, piece.memory, nullptr);
        g_card_bytes -= std::min(g_card_bytes.load(), piece.size);
    } else {
        Blocks& blocks = TheBlocks();
        std::lock_guard guard(blocks.mutex);
        std::map<u64, u64>& free = blocks.list[static_cast<size_t>(piece.block)].free;
        u64 start = piece.offset, length = piece.size;
        auto next = free.lower_bound(start);
        if (next != free.end() && next->first == start + length) { // joins the run after it
            length += next->second;
            next = free.erase(next);
        }
        if (next != free.begin()) {
            auto before = std::prev(next);
            if (before->first + before->second == start) { // ... and the run before it
                start = before->first;
                length += before->second;
                free.erase(before);
            }
        }
        free[start] = length;
    }
    piece = MemoryPiece{};
}

struct LevelPixels {
    u32 width, height;
    std::vector<u8> bytes; // the layers one after the other
};

// Puts the pixels of a texture's levels (plain row order) into `image`, through a staging buffer
// that has to live until `commands` have run. `shown` says the image is in use as a texture (its
// old pixels are replaced); otherwise it is new. `depth` as for CreateImage.
double g_staging_ms = 0, g_fill_ms = 0; // measurement: staging buffers made; pixels copied into them

// The bytes a copy's pixels take in a staging buffer: each level 16-byte aligned.
u64 StagingBytes(const std::vector<LevelPixels>& levels) {
    u64 total = 0;
    for (const LevelPixels& level : levels) {
        total += (level.bytes.size() + 15) & ~15ull;
    }
    return total;
}

// Where a copy's pixels wait for the card: a piece of the cache's staging ring (`ring` set, its
// mapping at `mapped`), or a buffer of the copy's own, made here into `own` and `own_memory`.
struct Staging {
    VkBuffer ring = VK_NULL_HANDLE;
    u64 offset = 0;
    u8* mapped = nullptr;
    VkBuffer* own = nullptr;
    VkDeviceMemory* own_memory = nullptr;
};

bool SendPixels(const Host::Presenter::Graphics& g, VkCommandBuffer commands, VkImage image,
                const std::vector<LevelPixels>& levels, u32 layers, u32 depth, bool shown, const Staging& place) {
    LARGE_INTEGER ticks, from, to;
    QueryPerformanceFrequency(&ticks);
    QueryPerformanceCounter(&from);
    VkBuffer staging = place.ring;
    u64 base = place.offset;
    u8* mapped = place.mapped;
    if (staging == VK_NULL_HANDLE) {
        VkBufferCreateInfo buffer{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        buffer.size = StagingBytes(levels);
        buffer.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
        buffer.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        VkMemoryRequirements needs{};
        VkMemoryAllocateInfo allocate{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        void* own_mapped = nullptr;
        if (Vk::vkCreateBuffer(g.device, &buffer, nullptr, place.own) != VK_SUCCESS) {
            return false;
        }
        Vk::vkGetBufferMemoryRequirements(g.device, *place.own, &needs);
        allocate.allocationSize = needs.size;
        allocate.memoryTypeIndex = MemoryType(g, needs.memoryTypeBits,
                                              VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                                                  VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        if (Vk::vkAllocateMemory(g.device, &allocate, nullptr, place.own_memory) != VK_SUCCESS ||
            Vk::vkBindBufferMemory(g.device, *place.own, *place.own_memory, 0) != VK_SUCCESS ||
            Vk::vkMapMemory(g.device, *place.own_memory, 0, VK_WHOLE_SIZE, 0, &own_mapped) != VK_SUCCESS) {
            return false;
        }
        staging = *place.own;
        base = 0;
        mapped = static_cast<u8*>(own_mapped);
    }
    QueryPerformanceCounter(&to);
    g_staging_ms += static_cast<double>(to.QuadPart - from.QuadPart) * 1000.0 / ticks.QuadPart;
    from = to;
    const VkImageSubresourceRange whole{VK_IMAGE_ASPECT_COLOR_BIT, 0, static_cast<u32>(levels.size()), 0, layers};
    VkImageMemoryBarrier barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    barrier.srcAccessMask = shown ? VK_ACCESS_SHADER_READ_BIT : 0;
    barrier.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    barrier.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED; // the old pixels are not kept
    barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.image = image;
    barrier.subresourceRange = whole;
    Vk::vkCmdPipelineBarrier(commands,
                             shown ? VK_PIPELINE_STAGE_ALL_COMMANDS_BIT : VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                             VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &barrier);
    std::vector<VkBufferImageCopy> regions(levels.size());
    u64 offset = 0;
    for (size_t n = 0; n < levels.size(); ++n) {
        std::memcpy(mapped + offset, levels[n].bytes.data(), levels[n].bytes.size());
        regions[n].bufferOffset = base + offset;
        regions[n].imageSubresource =
            VkImageSubresourceLayers{VK_IMAGE_ASPECT_COLOR_BIT, static_cast<u32>(n), 0, layers};
        const u32 slices = depth >> n != 0 ? depth >> n : 1;
        regions[n].imageExtent = VkExtent3D{levels[n].width, levels[n].height, depth != 0 ? slices : 1};
        offset += (levels[n].bytes.size() + 15) & ~15ull;
    }
    QueryPerformanceCounter(&to);
    g_fill_ms += static_cast<double>(to.QuadPart - from.QuadPart) * 1000.0 / ticks.QuadPart;
    Vk::vkCmdCopyBufferToImage(commands, staging, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                               static_cast<u32>(regions.size()), regions.data());
    barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    barrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    barrier.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    Vk::vkCmdPipelineBarrier(commands, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0,
                             nullptr, 0, nullptr, 1, &barrier);
    return true;
}

// A texture on the card from pixels in plain row order. Records into `commands`; the staging
// buffer it returns has to live until those commands have run.
// `depth` other than 0 makes a volume of that many slices (each level has half the one before).
bool CreateImage(const Host::Presenter::Graphics& g, VkCommandBuffer commands, VkFormat format,
                 const std::vector<LevelPixels>& levels, u32 layers, u32 first_level, u32 first_layer,
                 u32 shown_layers, VkComponentMapping mapping, VkImageView* view, const Staging& staging,
                 u32 depth = 0, VkImage* made = nullptr, MemoryPiece* made_memory = nullptr) {
    VkImageCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    info.imageType = depth != 0 ? VK_IMAGE_TYPE_3D : VK_IMAGE_TYPE_2D;
    info.format = format;
    info.extent = VkExtent3D{levels[0].width, levels[0].height, depth != 0 ? depth : 1};
    info.mipLevels = static_cast<u32>(levels.size());
    info.arrayLayers = layers;
    info.samples = VK_SAMPLE_COUNT_1_BIT;
    info.tiling = VK_IMAGE_TILING_OPTIMAL;
    info.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    if (Config::Get().gpu_dump_textures != 0 || Config::Get().gpu_dump_texture != 0) {
        info.usage |= VK_IMAGE_USAGE_TRANSFER_SRC_BIT; // read back (DumpLevels)
    }
    VkImage image = VK_NULL_HANDLE;
    MemoryPiece memory;
    if (Vk::vkCreateImage(g.device, &info, nullptr, &image) != VK_SUCCESS) {
        return false;
    }
    if (!TakeMemory(g, image, &memory)) {
        Vk::vkDestroyImage(g.device, image, nullptr);
        return false;
    }
    if (made != nullptr) {
        *made = image;
    }
    if (made_memory != nullptr) {
        *made_memory = memory;
    }
    if (!SendPixels(g, commands, image, levels, layers, depth, false, staging)) {
        return false;
    }
    VkImageViewCreateInfo view_info{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    view_info.image = image;
    view_info.viewType = depth != 0 ? VK_IMAGE_VIEW_TYPE_3D : VK_IMAGE_VIEW_TYPE_2D_ARRAY;
    view_info.format = format;
    view_info.components = mapping;
    view_info.subresourceRange = VkImageSubresourceRange{
        VK_IMAGE_ASPECT_COLOR_BIT, first_level, info.mipLevels - first_level, first_layer, shown_layers};
    return Vk::vkCreateImageView(g.device, &view_info, nullptr, view) == VK_SUCCESS;
}

// A flat texture on the card with nothing in it yet (gpu_card_textures: the renderer fills it in
// its batch). Its view as CreateImage's. Nothing is kept when a part fails.
bool CreateEmptyImage(const Host::Presenter::Graphics& g, VkFormat format, u32 width, u32 height, u32 levels,
                      u32 layers, u32 first_level, u32 first_layer, u32 shown_layers, VkComponentMapping mapping,
                      VkImageView* view, VkImage* made, MemoryPiece* made_memory) {
    VkImageCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    info.imageType = VK_IMAGE_TYPE_2D;
    info.format = format;
    info.extent = VkExtent3D{width, height, 1};
    info.mipLevels = levels;
    info.arrayLayers = layers;
    info.samples = VK_SAMPLE_COUNT_1_BIT;
    info.tiling = VK_IMAGE_TILING_OPTIMAL;
    info.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    VkImage image = VK_NULL_HANDLE;
    if (Vk::vkCreateImage(g.device, &info, nullptr, &image) != VK_SUCCESS) {
        return false;
    }
    MemoryPiece memory;
    if (!TakeMemory(g, image, &memory)) {
        Vk::vkDestroyImage(g.device, image, nullptr);
        return false;
    }
    VkImageViewCreateInfo view_info{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    view_info.image = image;
    view_info.viewType = VK_IMAGE_VIEW_TYPE_2D_ARRAY;
    view_info.format = format;
    view_info.components = mapping;
    view_info.subresourceRange =
        VkImageSubresourceRange{VK_IMAGE_ASPECT_COLOR_BIT, first_level, levels - first_level, first_layer, shown_layers};
    if (Vk::vkCreateImageView(g.device, &view_info, nullptr, view) != VK_SUCCESS) {
        Vk::vkDestroyImage(g.device, image, nullptr);
        GiveBackMemory(g, memory);
        return false;
    }
    *made = image;
    *made_memory = memory;
    return true;
}

// gpu_dump_textures: a texture's levels (first layer) read back from the card, side by side in
// one picture, local\captures\tex-<address>-....png; and, for each level, how far it is from the
// level before it made half as big (the mean difference of the colour channels, 0..255). A level
// made from the one before it is close to it; one whose bytes came from the wrong place is not.
// Waits for the card: a tool for test runs.
void DumpLevels(const Host::Presenter::Graphics& g, VkCommandBuffer commands, VkFence fence, VkImage image,
                VkFormat format, u32 width, u32 height, u32 levels, const Description& d, u32 layer = 0) {
    VkFormatProperties properties{};
    Vk::vkGetPhysicalDeviceFormatProperties(g.physical, format, &properties);
    if ((properties.optimalTilingFeatures & VK_FORMAT_FEATURE_BLIT_SRC_BIT) == 0) {
        LOG_INFO(kLog, "texture dump: %#llx (format %u/%u): the card cannot copy out of this format", d.address,
                 d.data_format, d.number_format);
        return;
    }
    std::vector<u32> x_of(levels), w_of(levels), h_of(levels);
    u32 strip_width = 0;
    for (u32 n = 0; n < levels; ++n) {
        w_of[n] = std::max(1u, width >> n);
        h_of[n] = std::max(1u, height >> n);
        x_of[n] = strip_width;
        strip_width += w_of[n] + 2;
    }
    const u32 strip_height = height;
    VkImageCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    info.imageType = VK_IMAGE_TYPE_2D;
    info.format = VK_FORMAT_R16G16B16A16_SFLOAT; // high range kept: gpu_dump_gain makes dark ones visible
    info.extent = VkExtent3D{strip_width, strip_height, 1};
    info.mipLevels = 1;
    info.arrayLayers = 1;
    info.samples = VK_SAMPLE_COUNT_1_BIT;
    info.tiling = VK_IMAGE_TILING_OPTIMAL;
    info.usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    VkImage strip = VK_NULL_HANDLE;
    VkDeviceMemory strip_memory = VK_NULL_HANDLE, host_memory = VK_NULL_HANDLE;
    VkBuffer host = VK_NULL_HANDLE;
    void* mapped = nullptr;
    const u64 bytes = 8ull * strip_width * strip_height;
    VkBufferCreateInfo buffer{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    buffer.size = bytes;
    buffer.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    buffer.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    VkMemoryRequirements needs{};
    VkMemoryAllocateInfo allocate{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    bool ready = Vk::vkCreateImage(g.device, &info, nullptr, &strip) == VK_SUCCESS;
    if (ready) {
        Vk::vkGetImageMemoryRequirements(g.device, strip, &needs);
        allocate.allocationSize = needs.size;
        allocate.memoryTypeIndex = MemoryType(g, needs.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        ready = Vk::vkAllocateMemory(g.device, &allocate, nullptr, &strip_memory) == VK_SUCCESS &&
                Vk::vkBindImageMemory(g.device, strip, strip_memory, 0) == VK_SUCCESS &&
                Vk::vkCreateBuffer(g.device, &buffer, nullptr, &host) == VK_SUCCESS;
    }
    if (ready) {
        Vk::vkGetBufferMemoryRequirements(g.device, host, &needs);
        allocate.allocationSize = needs.size;
        allocate.memoryTypeIndex = MemoryType(g, needs.memoryTypeBits,
                                              VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        ready = allocate.memoryTypeIndex != ~0u &&
                Vk::vkAllocateMemory(g.device, &allocate, nullptr, &host_memory) == VK_SUCCESS &&
                Vk::vkBindBufferMemory(g.device, host, host_memory, 0) == VK_SUCCESS &&
                Vk::vkMapMemory(g.device, host_memory, 0, VK_WHOLE_SIZE, 0, &mapped) == VK_SUCCESS;
    }
    if (ready) {
        const auto image_barrier = [&](VkImage which, VkImageLayout from, VkImageLayout to, VkAccessFlags written,
                                       VkAccessFlags used, VkPipelineStageFlags after, VkPipelineStageFlags before) {
            VkImageMemoryBarrier barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
            barrier.srcAccessMask = written;
            barrier.dstAccessMask = used;
            barrier.oldLayout = from;
            barrier.newLayout = to;
            barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            barrier.image = which;
            barrier.subresourceRange = VkImageSubresourceRange{VK_IMAGE_ASPECT_COLOR_BIT, 0, VK_REMAINING_MIP_LEVELS, 0,
                                                               VK_REMAINING_ARRAY_LAYERS};
            Vk::vkCmdPipelineBarrier(commands, after, before, 0, 0, nullptr, 0, nullptr, 1, &barrier);
        };
        VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        Vk::vkResetCommandBuffer(commands, 0);
        Vk::vkBeginCommandBuffer(commands, &begin);
        image_barrier(image, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                      VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                      VK_PIPELINE_STAGE_TRANSFER_BIT);
        image_barrier(strip, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0,
                      VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
        const VkClearColorValue magenta{{1.0f, 0.0f, 1.0f, 1.0f}};
        const VkImageSubresourceRange whole{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        Vk::vkCmdClearColorImage(commands, strip, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &magenta, 1, &whole);
        image_barrier(strip, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                      VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                      VK_PIPELINE_STAGE_TRANSFER_BIT);
        for (u32 n = 0; n < levels; ++n) {
            VkImageBlit blit{};
            blit.srcSubresource = VkImageSubresourceLayers{VK_IMAGE_ASPECT_COLOR_BIT, n, layer, 1};
            blit.srcOffsets[1] = VkOffset3D{static_cast<s32>(w_of[n]), static_cast<s32>(h_of[n]), 1};
            blit.dstSubresource = VkImageSubresourceLayers{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            blit.dstOffsets[0] = VkOffset3D{static_cast<s32>(x_of[n]), 0, 0};
            blit.dstOffsets[1] = VkOffset3D{static_cast<s32>(x_of[n] + w_of[n]), static_cast<s32>(h_of[n]), 1};
            Vk::vkCmdBlitImage(commands, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, strip,
                               VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit, VK_FILTER_NEAREST);
        }
        image_barrier(image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, 0,
                      VK_ACCESS_SHADER_READ_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT);
        image_barrier(strip, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                      VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                      VK_PIPELINE_STAGE_TRANSFER_BIT);
        VkBufferImageCopy copy{};
        copy.imageSubresource = VkImageSubresourceLayers{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        copy.imageExtent = VkExtent3D{strip_width, strip_height, 1};
        Vk::vkCmdCopyImageToBuffer(commands, strip, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, host, 1, &copy);
        VkMemoryBarrier to_host{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        to_host.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        to_host.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
        Vk::vkCmdPipelineBarrier(commands, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &to_host, 0,
                                 nullptr, 0, nullptr);
        Vk::vkEndCommandBuffer(commands);
        VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        submit.commandBufferCount = 1;
        submit.pCommandBuffers = &commands;
        Vk::vkResetFences(g.device, 1, &fence);
        ready = Vk::vkQueueSubmit(g.queue, 1, &submit, fence) == VK_SUCCESS &&
                Vk::vkWaitForFences(g.device, 1, &fence, VK_TRUE, UINT64_MAX) == VK_SUCCESS;
    }
    if (ready) {
        // The 16-bit floats as bytes: times the gain, clipped at 1.
        std::vector<u8> shown(4ull * strip_width * strip_height);
        const float gain = static_cast<float>(Config::Get().gpu_dump_gain != 0 ? Config::Get().gpu_dump_gain : 1);
        for (size_t i = 0; i < shown.size(); ++i) {
            u16 half;
            std::memcpy(&half, static_cast<const u8*>(mapped) + 2 * i, 2);
            const u32 exponent = (half >> 10) & 0x1F, fraction = half & 0x3FF;
            float value = exponent == 0    ? static_cast<float>(fraction) * (1.0f / 16777216.0f)
                          : exponent == 31 ? 65504.0f
                                           : std::ldexp(static_cast<float>(fraction | 0x400), static_cast<int>(exponent) - 25);
            value = (half & 0x8000) != 0 ? 0.0f : value * (i % 4 == 3 ? 1.0f : gain);
            shown[i] = static_cast<u8>(value >= 1.0f ? 255 : static_cast<int>(value * 255.0f + 0.5f));
        }
        const u8* px = shown.data();
        const auto at = [&](u32 x, u32 y, u32 c) { return static_cast<int>(px[4ull * (static_cast<u64>(y) * strip_width + x) + c]); };
        std::string distances;
        for (u32 n = 1; n < levels; ++n) {
            double sum = 0;
            u64 count = 0;
            for (u32 y = 0; y < h_of[n]; ++y) {
                for (u32 x = 0; x < w_of[n]; ++x) {
                    for (u32 c = 0; c < 3; ++c) {
                        int parent = 0, parts = 0;
                        for (u32 dy = 0; dy < 2; ++dy) {
                            for (u32 dx = 0; dx < 2; ++dx) {
                                const u32 px_ = 2 * x + dx, py_ = 2 * y + dy;
                                if (px_ < w_of[n - 1] && py_ < h_of[n - 1]) {
                                    parent += at(x_of[n - 1] + px_, py_, c);
                                    ++parts;
                                }
                            }
                        }
                        sum += std::abs(at(x_of[n] + x, y, c) - static_cast<double>(parent) / (parts != 0 ? parts : 1));
                        ++count;
                    }
                }
            }
            char part[24];
            std::snprintf(part, sizeof(part), "%s%.1f", n == 1 ? "" : " ", count != 0 ? sum / count : 0.0);
            distances += part;
        }
        std::vector<u32> argb(static_cast<size_t>(strip_width) * strip_height);
        for (size_t i = 0; i < argb.size(); ++i) {
            argb[i] = 0xFF000000u | (static_cast<u32>(px[4 * i]) << 16) | (static_cast<u32>(px[4 * i + 1]) << 8) |
                      px[4 * i + 2];
        }
        const std::wstring folder = Config::Get().root_dir + L"\\local\\captures\\textures";
        std::error_code ignored;
        std::filesystem::create_directories(folder, ignored);
        wchar_t name[96];
        std::swprintf(name, std::size(name), L"\\tex-%llx-%ux%u-f%u-%u-a%u-l%u.png", d.address, width, height,
                      d.data_format, d.number_format, d.arrangement, layer);
        const bool saved = Png::Write(folder + name, argb.data(), strip_width, strip_height);
        LOG_INFO(kLog, "texture dump: %#llx, %ux%u, type %u, format %u/%u, arrangement %u, %u level(s) from %u, row %u, "
                       "padded %u, layer %u of %u: level distances from the one before made smaller: %s%s",
                 d.address, width, height, d.type, d.data_format, d.number_format, d.arrangement, levels,
                 d.first_level, d.row_length, d.padded ? 1 : 0, layer, d.stored_layers, distances.c_str(),
                 saved ? "" : " (picture not saved)");
    } else {
        LOG_WARN(kLog, "texture dump: %#llx could not be read back", d.address);
    }
    if (host != VK_NULL_HANDLE) {
        Vk::vkDestroyBuffer(g.device, host, nullptr);
    }
    if (host_memory != VK_NULL_HANDLE) {
        Vk::vkFreeMemory(g.device, host_memory, nullptr);
    }
    if (strip != VK_NULL_HANDLE) {
        Vk::vkDestroyImage(g.device, strip, nullptr);
    }
    if (strip_memory != VK_NULL_HANDLE) {
        Vk::vkFreeMemory(g.device, strip_memory, nullptr);
    }
}

// ---- Button icons (button_icons): the icons of the bound keys over the PS4 button glyphs ----
// Every PS4 button glyph the game draws (prompts, menus, tutorials) comes from one texture, the UI
// symbol atlas (entry 7 of lang_*_text.xpps, the same in every language): 512x512, one level, one
// layer, 32 bits a pixel, known by the FNV-1a 64 of its bytes in the game's memory (kAtlasKey;
// button_icons_find logs the keys of the candidates). With button_icons on it goes to the card at
// four times its size: the game's own pixels enlarged, and, while the keyboard and mouse were used
// last (Host::Gamepad::KeyboardMouseLast), each glyph's cell painted with the icon of the key or
// mouse button bound to that PS4 control (Host::Gamepad::IconName), from its @4x picture in
// assets\button-icons. The translated programs keep seeing 512x512 (Gcn::kSlotFourTimes). The
// game keeps the atlas upside down: the upright cell at (x, y), w x h, lies in texture rows
// 512 - y - h to 512 - y - 1, in reverse order.
constexpr u64 kAtlasKey = 0x12138d8479e36e34ull;
constexpr u32 kAtlasSide = 512;
constexpr u32 kAtlasScale = 4;
constexpr u32 kAtlasCardSide = kAtlasSide * kAtlasScale;

struct GlyphCell {
    u32 x, y, width, height; // in the upright atlas, in the game's pixels
    Host::Gamepad::Control control;
};

constexpr GlyphCell kGlyphCells[] = {
    {102, 263, 50, 50, Host::Gamepad::Control::kCross},
    {153, 263, 50, 50, Host::Gamepad::Control::kCircle},
    {0, 263, 50, 50, Host::Gamepad::Control::kSquare},
    {51, 263, 50, 50, Host::Gamepad::Control::kTriangle},
    {0, 212, 58, 50, Host::Gamepad::Control::kL1},
    {118, 212, 58, 50, Host::Gamepad::Control::kR1},
    {59, 212, 58, 50, Host::Gamepad::Control::kL2},
    {257, 0, 58, 50, Host::Gamepad::Control::kR2},
    {354, 51, 58, 50, Host::Gamepad::Control::kL3},
    {316, 0, 58, 50, Host::Gamepad::Control::kR3},
    {295, 51, 58, 50, Host::Gamepad::Control::kLeftStick},
    {413, 51, 58, 50, Host::Gamepad::Control::kRightStick},
    {236, 212, 58, 50, Host::Gamepad::Control::kOptions}, // the one in running text
    {177, 212, 58, 50, Host::Gamepad::Control::kOptions}, // the other drawing
    {204, 263, 50, 50, Host::Gamepad::Control::kDpad},    // the whole d-pad
    {255, 263, 50, 50, Host::Gamepad::Control::kRight},
    {306, 102, 50, 50, Host::Gamepad::Control::kUp},
    {357, 102, 50, 50, Host::Gamepad::Control::kLeft},
    {408, 102, 50, 50, Host::Gamepad::Control::kDown},
    {255, 314, 50, 50, Host::Gamepad::Control::kL2}, // the big ones
    {357, 153, 50, 50, Host::Gamepad::Control::kR2},
    {408, 153, 50, 50, Host::Gamepad::Control::kL3},
    {459, 153, 50, 50, Host::Gamepad::Control::kR3},
    {204, 314, 50, 50, Host::Gamepad::Control::kL1},
    {306, 153, 50, 50, Host::Gamepad::Control::kR1},
};

// An icon's picture: rows from the top, red, green, blue, alpha (not premultiplied).
using IconPicture = Prompts::Image;

// The icons' folder: assets\button-icons in the project folder, else next to the program (a
// release); empty when neither has it.
const std::wstring& IconFolder() {
    static const std::wstring folder = [] {
        std::vector<std::wstring> places{Config::Get().root_dir + L"\\assets\\button-icons"};
        wchar_t program[MAX_PATH] = {};
        const DWORD length = GetModuleFileNameW(nullptr, program, MAX_PATH);
        if (length != 0 && length < MAX_PATH) {
            const std::wstring path(program, length);
            places.push_back(path.substr(0, path.find_last_of(L"\\/")) + L"\\assets\\button-icons");
        }
        for (const std::wstring& place : places) {
            std::error_code ignored;
            if (std::filesystem::is_directory(std::filesystem::path(place) / L"keys", ignored)) {
                return place;
            }
        }
        return std::wstring{};
    }();
    return folder;
}

// An icon by name (key_Space, mouse_left, move_WASD, xbox_a...): keys\, mouse\ or xbox\ in IconFolder, its @4x
// picture (the plain one when that is missing). Read once, on first use; null when it cannot be.
const IconPicture* IconOf(const std::string& name) {
    if (name.empty()) {
        return nullptr;
    }
    static std::mutex mutex;
    static std::map<std::string, IconPicture> icons;
    std::lock_guard guard(mutex);
    if (const auto known = icons.find(name); known != icons.end()) {
        return known->second.width != 0 ? &known->second : nullptr;
    }
    IconPicture& icon = icons[name];
    const std::wstring& folder = IconFolder();
    if (folder.empty()) {
        return nullptr;
    }
    const std::wstring path = folder +
                              (name.starts_with("xbox_")    ? L"\\xbox\\"
                               : name.starts_with("mouse_") ? L"\\mouse\\"
                                                            : L"\\keys\\") +
                              std::wstring(name.begin(), name.end());
    std::string error;
    if (!Png::Read(path + L"@4x.png", &icon.rgba, &icon.width, &icon.height, &error) &&
        !Png::Read(path + L".png", &icon.rgba, &icon.width, &icon.height, &error)) {
        icon = IconPicture{};
        LOG_WARN(kLog, "button icons: %s could not be read (%s): the game's own glyph stays there", name.c_str(),
                 error.c_str());
        return nullptr;
    }
    return &icon;
}

// The game's pixels (four bytes each, in any order) at kAtlasScale times the size, mixed as the
// card's bilinear filter would: each new pixel's centre placed in the old picture, and the four old
// pixels around it weighed by distance (the edges repeat).
std::vector<u8> Enlarge(const u8* in, u32 width, u32 height) {
    struct Tap {
        u32 first, second; // the old pixels
        u32 weight;        // of the second, in 1/256
    };
    const auto taps = [](u32 size) {
        std::vector<Tap> list(static_cast<size_t>(size) * kAtlasScale);
        for (size_t i = 0; i < list.size(); ++i) {
            const double at = (static_cast<double>(i) + 0.5) / kAtlasScale - 0.5;
            const double below = std::floor(at);
            const s32 first = static_cast<s32>(below);
            const s32 last = static_cast<s32>(size) - 1;
            list[i] = Tap{static_cast<u32>(std::clamp(first, 0, last)), static_cast<u32>(std::clamp(first + 1, 0, last)),
                          static_cast<u32>(std::lround((at - below) * 256.0))};
        }
        return list;
    };
    const std::vector<Tap> across = taps(width), down = taps(height);
    const u32 out_width = width * kAtlasScale, out_height = height * kAtlasScale;
    std::vector<u8> out(4ull * out_width * out_height);
    for (u32 y = 0; y < out_height; ++y) {
        const Tap& v = down[y];
        const u8* upper = in + 4ull * v.first * width;
        const u8* lower = in + 4ull * v.second * width;
        u8* row = out.data() + 4ull * y * out_width;
        for (u32 x = 0; x < out_width; ++x) {
            const Tap& h = across[x];
            for (u32 c = 0; c < 4; ++c) {
                const u32 top = upper[4 * h.first + c] * (256 - h.weight) + upper[4 * h.second + c] * h.weight;
                const u32 bottom = lower[4 * h.first + c] * (256 - h.weight) + lower[4 * h.second + c] * h.weight;
                row[4 * x + c] = static_cast<u8>((top * (256 - v.weight) + bottom * v.weight + 32768) >> 16);
            }
        }
    }
    return out;
}

// `icon` made to fit a cell of width x height, its shape kept and centred, with transparent pixels
// around it (red, green, blue, alpha). Each new pixel mixes the icon's pixels under it with a tent
// as wide as the step between them (a plain bilinear one when the icon grows), the colours weighed
// by their alpha so that the edges do not darken.
std::vector<u8> FitIcon(const IconPicture& icon, u32 width, u32 height) {
    const double scale = std::min(static_cast<double>(width) / icon.width, static_cast<double>(height) / icon.height);
    const u32 fit_width = std::clamp<u32>(static_cast<u32>(std::lround(icon.width * scale)), 1, width);
    const u32 fit_height = std::clamp<u32>(static_cast<u32>(std::lround(icon.height * scale)), 1, height);
    struct Weight {
        u32 at;
        float weight;
    };
    const auto weights = [](u32 from, u32 to) {
        std::vector<std::vector<Weight>> list(to);
        const double step = static_cast<double>(from) / to, reach = std::max(1.0, step);
        for (u32 i = 0; i < to; ++i) {
            const double centre = (i + 0.5) * step - 0.5;
            float sum = 0.0f;
            for (s64 j = static_cast<s64>(std::ceil(centre - reach)); j <= static_cast<s64>(std::floor(centre + reach)); ++j) {
                const float weight = static_cast<float>(1.0 - std::abs(static_cast<double>(j) - centre) / reach);
                if (weight > 0.0f) {
                    list[i].push_back(Weight{static_cast<u32>(std::clamp<s64>(j, 0, from - 1)), weight});
                    sum += weight;
                }
            }
            for (Weight& w : list[i]) {
                w.weight /= sum;
            }
        }
        return list;
    };
    const auto across = weights(icon.width, fit_width), down = weights(icon.height, fit_height);
    // Across first: the icon's rows at the new width, premultiplied (alpha 0..1, colours 0..255 times it).
    std::vector<float> wide(4ull * fit_width * icon.height);
    for (u32 y = 0; y < icon.height; ++y) {
        const u8* row = icon.rgba.data() + 4ull * y * icon.width;
        for (u32 x = 0; x < fit_width; ++x) {
            float* sum = wide.data() + 4ull * (static_cast<u64>(y) * fit_width + x);
            for (const Weight& w : across[x]) {
                const u8* pixel = row + 4ull * w.at;
                const float alpha = pixel[3] / 255.0f * w.weight;
                for (u32 c = 0; c < 3; ++c) {
                    sum[c] += pixel[c] * alpha;
                }
                sum[3] += alpha;
            }
        }
    }
    std::vector<u8> cell(4ull * width * height, 0);
    const u32 left = (width - fit_width) / 2, top = (height - fit_height) / 2;
    for (u32 y = 0; y < fit_height; ++y) {
        for (u32 x = 0; x < fit_width; ++x) {
            float sum[4] = {};
            for (const Weight& w : down[y]) {
                const float* pixel = wide.data() + 4ull * (static_cast<u64>(w.at) * fit_width + x);
                for (u32 c = 0; c < 4; ++c) {
                    sum[c] += pixel[c] * w.weight;
                }
            }
            if (sum[3] <= 0.0f) {
                continue;
            }
            u8* out = cell.data() + 4ull * (static_cast<u64>(top + y) * width + left + x);
            for (u32 c = 0; c < 3; ++c) {
                out[c] = static_cast<u8>(std::clamp(std::lround(sum[c] / sum[3]), 0L, 255L));
            }
            out[3] = static_cast<u8>(std::clamp(std::lround(sum[3] * 255.0f), 0L, 255L));
        }
    }
    return cell;
}

// The icons of `family` over their cells of the enlarged atlas (`pixels`: rows as the game keeps
// them, four bytes a pixel): for the keyboard and mouse those of the current bindings, for an
// Xbox-style controller its buttons (assets\button-icons\xbox); a control with no icon keeps the
// game's glyph. Each of an
// icon's channels goes to the byte the texture shows in that channel (`select`): a texture that
// stores blue first shows that byte as its red, so it gets the icon's red there and the icon's blue
// in its third byte. A channel the texture shows as a constant is left alone.
void PaintIcons(u8 family, const u32 select[4], u8* pixels) {
    for (const GlyphCell& cell : kGlyphCells) {
        const std::string name = family == kXboxFamily ? Host::Gamepad::XboxIconName(cell.control)
                                                       : Host::Gamepad::IconName(cell.control);
        const IconPicture* icon = name.empty() ? nullptr : IconOf(name);
        if (icon == nullptr) {
            continue;
        }
        const u32 width = cell.width * kAtlasScale, height = cell.height * kAtlasScale;
        const std::vector<u8> picture = FitIcon(*icon, width, height);
        for (u32 r = 0; r < height; ++r) {
            const u32 row = kAtlasCardSide - cell.y * kAtlasScale - 1 - r; // upside down
            u8* out = pixels + (static_cast<u64>(row) * kAtlasCardSide + cell.x * kAtlasScale) * 4;
            const u8* in = picture.data() + static_cast<u64>(r) * width * 4;
            for (u32 i = 0; i < width; ++i) {
                for (u32 c = 0; c < 4; ++c) {
                    if (select[c] >= 4) {
                        out[4 * i + select[c] - 4] = in[4 * i + c];
                    }
                }
            }
        }
    }
}

// Whether a texture may be the glyph atlas, or button_icons_find looks at it: 512x512, one level,
// one layer, 32-bit colour, two-dimensional. Any other texture costs these few comparisons.
bool IconCandidate(const Description& d) {
    const Config::Settings& config = Config::Get();
    if (!(config.button_icons || config.button_icons_find) || d.type != kTypeTwoDimensional || d.levels != 1 ||
        d.stored_layers != 1 || d.data_format != 10 || (d.number_format != 0 && d.number_format != 9)) {
        return false;
    }
    if (config.button_icons_find && config.button_icons_find_all) { // the other prompt pictures too
        return d.width >= 16 && d.height >= 16 && d.width <= 1024 && d.height <= 1024;
    }
    return d.width == kAtlasSide && d.height == kAtlasSide;
}

// button_icons_find_all: until when (GetTickCount64) new pictures are saved, after F9 (NewFrame).
std::atomic<ULONGLONG> g_find_until{0};
// ... and up to which frame every texture a draw uses is saved (NewFrame, PlainSlot: one thread).
u64 g_find_frames_until = 0;

// A texture's key: FNV-1a 64 of its bytes in the game's memory.
u64 IconKey(u64 address, u64 bytes) {
    const u8* data = reinterpret_cast<const u8*>(address);
    u64 hash = 0xCBF29CE484222325ull;
    for (u64 i = 0; i < bytes; ++i) {
        hash = (hash ^ data[i]) * 0x100000001B3ull;
    }
    return hash;
}

// The pictures only the game's OPTIONS page draws with (its controller picture and others),
// found by comparing what a frame of the pause map and a frame of the OPTIONS page draw with (F9
// in button_icons_find_all, 21/11/2026; the programs alone are shared with the rest of the game).
// Known by their shape and the first 4 KiB of their bytes, so wherever the game loads them; the
// places they were seen at are a stopgap until their keys are listed (logged once each).
constexpr u64 kOptionsPageKeys[] = {0};
constexpr u64 kOptionsPageSeenAt[] = {0x10dfd61000ull, 0x10dfd61900ull, 0x10dfd62500ull,
                                      0x10e47e8000ull, 0x10e483e800ull, 0x10eadd8800ull};

bool IsOptionsPagePicture(const Description& d, u64 bytes) {
    const u64 first = std::min<u64>(bytes, 4096);
    if (first == 0 || !Readable(d.address, first)) {
        return false;
    }
    u64 key = IconKey(d.address, first) ^ (static_cast<u64>(d.width) << 48) ^ (static_cast<u64>(d.height) << 32) ^
              (static_cast<u64>(d.data_format) << 16) ^ d.number_format;
    const bool by_key = std::find(std::begin(kOptionsPageKeys), std::end(kOptionsPageKeys), key) !=
                        std::end(kOptionsPageKeys);
    const bool by_place = std::find(std::begin(kOptionsPageSeenAt), std::end(kOptionsPageSeenAt), d.address) !=
                          std::end(kOptionsPageSeenAt);
    if (by_place) {
        LOG_INFO(kLog, "OPTIONS page picture %#llx: %ux%u, format %u/%u, key %016llx%s", d.address, d.width,
                 d.height, d.data_format, d.number_format, static_cast<unsigned long long>(key),
                 by_key ? "" : ", not yet in kOptionsPageKeys");
    }
    return by_key || by_place;
}

// button_icons_find: a candidate seen for the first time (by its key) is logged and saved as
// local\captures\button-icons\<key>.png, rows as the game stores them (the glyph atlas shows
// upside down) and channels as the texture shows them (Png::Write keeps no alpha).
void FindIcons(u64 key, const Description& d, const u8* pixels) {
    static std::mutex mutex;
    static std::vector<u64> seen;
    {
        std::lock_guard guard(mutex);
        if (std::find(seen.begin(), seen.end(), key) != seen.end()) {
            return;
        }
        seen.push_back(key);
    }
    const auto channel = [&d](const u8* pixel, u32 c) -> u32 {
        return d.select[c] >= 4 ? pixel[d.select[c] - 4] : d.select[c] == 1 ? 255u : 0u;
    };
    // Laid over a dark grey (Png::Write keeps no alpha): white glyphs on a clear background show.
    std::vector<u32> argb(static_cast<size_t>(d.width) * d.height);
    for (size_t i = 0; i < argb.size(); ++i) {
        const u8* pixel = pixels + 4 * i;
        const u32 a = channel(pixel, 3);
        const auto over = [a](u32 c) { return (c * a + 48u * (255u - a)) / 255u; };
        argb[i] = 0xFF000000u | (over(channel(pixel, 0)) << 16) | (over(channel(pixel, 1)) << 8) | over(channel(pixel, 2));
    }
    const std::wstring folder = Config::Get().root_dir + L"\\local\\captures\\button-icons";
    std::error_code ignored;
    std::filesystem::create_directories(folder, ignored);
    wchar_t name[40];
    std::swprintf(name, std::size(name), L"\\%016llx.png", static_cast<unsigned long long>(key));
    const bool saved = Png::Write(folder + name, argb.data(), d.width, d.height);
    LOG_INFO(kLog, "button icons: candidate texture %016llx at %#llx, %ux%u (format %u/%u)%s",
             static_cast<unsigned long long>(key), d.address, d.width, d.height, d.data_format, d.number_format,
             saved ? ", saved in local\\captures\\button-icons" : " (picture not saved)");
}

// ---- Prompt pictures (prompt_pictures): the game's own prompt pictures outside the glyph atlas,
// painted for the hands used last ----
// A prompt picture is known by its content key (IconKey over all its bytes: the key the F8 draw
// list prints with moment_keys and button_icons_find logs), and looked at only when its shape is
// one of the list's, so other textures cost a few comparisons. Such a texture is put in order on
// the processor (not by the card), decoded (BC1/BC3, gpu/bc_decode.cpp) and sent to the card as
// 8-bit colour in the same slot (sRGB when the game's is): the game's draw, place, fade and size
// stay its own. For the keyboard and mouse or an Xbox-style controller its first level is painted
// and the others made by halving it; for a Sony controller each of the game's levels goes as it
// is (the game's picture). Always 8-bit colour, so a change of hands sends new pixels into the
// same image (Changed): decoded and painted once per change, never an image made anew. Keys from the inventory of 26/11/2026
// (local\handoff\work\secundario\stage1-inventory.md); the look approved by the owner the same day.
enum class PromptPaint : u8 {
    kBlank,        // drawn as nothing (the scanner's fingerprint, the scene's arrow: the plate says it all)
    kScannerPlate, // a touch pad plate with the family's pair (prompt_pictures.cpp): the finger key's block
                   // and the mouse, or the View button's block and the right stick
    kTouchPlate,   // the HUD's touch pad plate: the block of the key that presses the touch pad, alone
    // The game's coloured prompts (stage 6, owner 26/11/2026: "tem que ficar na cor do original"):
    // its symbol painted out and the family's glyph (assets\button-icons\stencil) laid in its place
    // in the symbol's own colour; the sprayed shape and its colour stay the game's.
    kStencilText,  // a white stencil "R2" / "L2" on a red, orange or grey block
    kCircleSymbol, // a blue triangle or a red square on a dark brush circle
    kDpadRadial,   // four keyboard labels inside the game's coloured directions
    kDpadUp,       // one keyboard label on the highlighted direction
    // The spray can's motion prompts (owner, 28/11/2026: "faz a plaquinha"; the pictures found by
    // Secundario, local\handoff\work\secundario\hcan.md): the game's drawing stays, and on the
    // keyboard and mouse the held key's sprayed block (spray\white\key_Z.png, key_X.png: the port's
    // bindings) goes in a corner. Xbox uses A and X in controller sensor mode.
    kBadgeSideways, // a hand holding the controller sideways on orange: Z held
    kBadgeShake,    // a strip of three pictures of Delsin shaking the can, on orange: X held
};
struct PromptPicture {
    u64 key;
    u32 width, height, data_format, levels;
    PromptPaint paint;
    // 16 of its bytes in the game's memory, at this offset from its address: a cheap first test,
    // so that only the real picture leaves the card's path (thousands of textures share each
    // shape). Chosen where no other texture of the shape in the 1.07 packs has the same bytes
    // (the first 16 bytes are a transparent corner shared by dozens; stage3b, 26/11/2026).
    u32 probe_offset;
    u8 probe[16];
    // The control the picture stands for (kStencilText, kCircleSymbol): its glyph's name is
    // Host::Gamepad::XboxIconName or IconName of it.
    Host::Gamepad::Control control = Host::Gamepad::Control::kCount;
};
constexpr PromptPicture kPromptPictures[] = {
    // The hand scanner (stage3-scanner-tests.md: it wants a finger moving across the touch pad;
    // on the keyboard and mouse, the finger key held and the mouse moved).
    {0xb07dfb8be256189cull, 256, 256, 37, 9, PromptPaint::kBlank, 0xfe0, // fingerprint, core_common 1605
     {0x60, 0xf1, 0xb6, 0x6d, 0x23, 0xf6, 0x6e, 0xec, 0xff, 0xff, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}},
    {0x52dc738ea742fd7aull, 512, 512, 37, 10, PromptPaint::kTouchPlate, 0xf20, // HUD plate, core_common 1606
     {0x01, 0x06, 0xb6, 0x6d, 0xdb, 0xb6, 0x6d, 0x1b, 0xff, 0xff, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}},
    // The scan's swipe hint in the scene, beside the scanner's screen during the close-up: the same
    // touch pad plate (no fingerprint) and a sprayed arrow across it. The plate gets the family's
    // pair (whose bare symbol carries its own arrow), the arrow goes. Three equal copies each, in
    // core_seaport, msn_vor and msn_smi (stage 4, 26/11/2026).
    {0x67c9f21d339deb12ull, 512, 512, 37, 10, PromptPaint::kScannerPlate, 0xf20, // plate, core_seaport 1065
     {0x01, 0x06, 0xb6, 0x6d, 0xdb, 0xb6, 0x6d, 0x1b, 0x20, 0x00, 0x00, 0x00, 0x55, 0x55, 0x55, 0xd5}},
    {0x36571df893abb648ull, 512, 256, 37, 10, PromptPaint::kBlank, 0x860, // arrow, core_seaport 1070
     {0x01, 0x06, 0xb6, 0x6d, 0xdb, 0x96, 0x6d, 0xd8, 0xff, 0xff, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}},
    // The game's coloured prompts (stage 6): keys computed from the 1.07 packs with LevelsOf's rules
    // (checked exact on the four above), probes unique among their shapes in every pack.
    {0x111ec840f04acb94ull, 256, 256, 37, 9, PromptPaint::kDpadRadial, 0x80, // down lit, core_common 2906
     {0x01, 0x15, 0xb6, 0x6d, 0xdb, 0xb6, 0x0d, 0x25, 0xfe, 0xf5, 0xdb, 0xdf, 0xff, 0xff, 0xff, 0xff}},
    {0xe4a0b2bf7b02270bull, 256, 256, 37, 9, PromptPaint::kDpadRadial, 0x80, // sides lit, core_common 2907
     {0x01, 0x13, 0xb6, 0x6d, 0xdb, 0xb6, 0x0d, 0x25, 0xfe, 0xf5, 0xdb, 0xdf, 0xff, 0xff, 0xff, 0xff}},
    {0x8f6266465f8cc649ull, 64, 64, 37, 7, PromptPaint::kDpadUp, 0x0, // blue, core_common 2910
     {0x00, 0x05, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x3c, 0x65, 0x9c, 0x44, 0xfe, 0x55, 0x57, 0x57}},
    {0xa52bab97bc09bdd5ull, 64, 64, 37, 7, PromptPaint::kDpadUp, 0x0, // red, core_common 2919
     {0x00, 0x05, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xe8, 0xd1, 0x82, 0xc8, 0xfe, 0x55, 0x57, 0x57}},
    {0x50063efcac76e23aull, 128, 128, 37, 8, PromptPaint::kCircleSymbol, 0x10, // blue triangle, core_common 2206
     {0x00, 0x05, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xdb, 0xc7, 0xfc, 0x02, 0xff, 0xff, 0xff, 0xff},
     Host::Gamepad::Control::kTriangle},
    {0x9ec6c8f85a7e4d9bull, 128, 128, 37, 8, PromptPaint::kCircleSymbol, 0x90, // red square, core_common 2207
     {0x01, 0x06, 0xb6, 0x6d, 0xdb, 0xb6, 0x61, 0x00, 0x45, 0xc9, 0x45, 0xc1, 0x00, 0x00, 0x80, 0xa8},
     Host::Gamepad::Control::kSquare},
    {0x1a5f5613489f2243ull, 128, 256, 37, 9, PromptPaint::kStencilText, 0x150, // orange R2, core_seaport 1067
     {0x09, 0x00, 0x49, 0x92, 0xa0, 0x49, 0x9f, 0x24, 0x60, 0xfc, 0xc6, 0xf7, 0xaa, 0xaa, 0xaa, 0xaa},
     Host::Gamepad::Control::kR2},
    {0xfa13e6dafc8776d5ull, 128, 256, 37, 9, PromptPaint::kStencilText, 0x0, // grey R2, core_seaport 1068
     {0x00, 0x05, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xff, 0xff, 0x49, 0x4a, 0xff, 0xff, 0xff, 0xff},
     Host::Gamepad::Control::kR2},
    {0x8a62379a088a0c9bull, 128, 256, 37, 9, PromptPaint::kStencilText, 0x150, // orange R2, core_seaport 1069
     {0x01, 0x06, 0x36, 0x6c, 0x67, 0x36, 0x67, 0xc3, 0x60, 0xfc, 0xc6, 0xf7, 0xaa, 0xaa, 0xaa, 0xaa},
     Host::Gamepad::Control::kR2},
    {0x3fc7e388cfc58377ull, 64, 128, 37, 8, PromptPaint::kStencilText, 0x30, // red R2, a8 573 (30 copies)
     {0x00, 0x05, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x88, 0x00, 0x00, 0x55, 0x55, 0x55, 0x15},
     Host::Gamepad::Control::kR2},
    {0x81261329a6873e62ull, 64, 128, 37, 8, PromptPaint::kStencilText, 0x30, // red L2, a8 574 (30 copies)
     {0x00, 0x05, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x04, 0xb1, 0x00, 0x00, 0x55, 0x55, 0x55, 0x95},
     Host::Gamepad::Control::kL2},
    // The same two in the large size of a8.hires.xpps (entries 1 and 199, 30 copies each): the one
    // the game shows at 1080p. The R2 is the spray can's "R2 Spray" block of the prologue's first
    // painting (the owner's session of 28/11/2026 22:00 replayed, local\captures\moment-5209-draws.txt,
    // pass 118 draw 1); keys and probes from the packs (local\handoff\work\secundario\r2spray-find.py).
    {0x25a6f0f5582207ddull, 128, 256, 37, 9, PromptPaint::kStencilText, 0x0, // R2, a8.hires 1
     {0x00, 0x05, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x61, 0x88, 0x21, 0x80, 0xaa, 0xaa, 0xa8, 0xa8},
     Host::Gamepad::Control::kR2},
    {0x4c78efd41b8e9847ull, 128, 256, 37, 9, PromptPaint::kStencilText, 0x0, // L2, a8.hires 199
     {0x00, 0x05, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xa2, 0x60, 0xa2, 0x58, 0x00, 0x7d, 0x07, 0x8d},
     Host::Gamepad::Control::kL2},
    // The spray can's motion prompts, each in the two sizes the packs hold (30 copies of each in
    // the a8 family). Keys and probes from the packs (local\handoff\work\secundario\hcan-keys.py,
    // hcan-probe.py, 28/11/2026: the method gives exactly the keys hcan.md had for the small ones);
    // each probe is unique among every texture of its shape.
    {0xc6e6beddbfcc018eull, 128, 128, 37, 8, PromptPaint::kBadgeSideways, 0x60, // sideways, a8 391
     {0x00, 0x05, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xc6, 0xab, 0x00, 0x00, 0x55, 0x55, 0x55, 0x15}},
    {0xfab45b8114fb4767ull, 256, 256, 37, 9, PromptPaint::kBadgeSideways, 0x0, // sideways, a8 391, larger
     {0x00, 0x05, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xe6, 0xf7, 0xe0, 0xeb, 0xff, 0xff, 0xff, 0xff}},
    {0x724c9116f4aa28b1ull, 512, 128, 37, 10, PromptPaint::kBadgeShake, 0x60, // shake strip, a8 388
     {0x00, 0x05, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xc6, 0xab, 0x00, 0x00, 0x55, 0x55, 0x55, 0x15}},
    {0xa748e9d323956e83ull, 1024, 256, 37, 11, PromptPaint::kBadgeShake, 0x0, // shake strip, a8 388, larger
     {0x00, 0x05, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xe6, 0xf7, 0xe0, 0xeb, 0xff, 0xff, 0xff, 0xff}},
};

// Whether a texture may be one of kPromptPictures (and the setting is on): its shape, then its probe bytes.
const PromptPicture* PromptShape(const Description& d) {
    if (!Config::Get().prompt_pictures || d.type != kTypeTwoDimensional || d.stored_layers != 1) {
        return nullptr;
    }
    for (const PromptPicture& p : kPromptPictures) {
        if (d.width == p.width && d.height == p.height && d.data_format == p.data_format && d.levels == p.levels &&
            Readable(d.address + p.probe_offset, sizeof(p.probe)) &&
            std::memcmp(reinterpret_cast<const void*>(d.address + p.probe_offset), p.probe, sizeof(p.probe)) == 0) {
            return &p;
        }
    }
    return nullptr;
}

const PromptPicture* PromptByKey(u64 key) {
    for (const PromptPicture& p : kPromptPictures) {
        if (p.key == key) {
            return &p;
        }
    }
    return nullptr;
}

// A glyph for the coloured prompts in assets\button-icons\stencil (tools\draw_stencil_glyphs.ps1),
// by its icon name (xbox_rt, key_F, mouse_left ...), read once; empty when there is none (a key
// with no glyph: the game's picture stays).
const Prompts::Image& StencilGlyph(const std::string& name) {
    static std::mutex mutex;
    static std::map<std::string, Prompts::Image> images;
    std::lock_guard guard(mutex);
    if (const auto known = images.find(name); known != images.end()) {
        return known->second;
    }
    Prompts::Image& image = images[name];
    std::string error;
    const std::wstring& folder = IconFolder();
    if (name.empty() || folder.empty() ||
        !Png::Read(folder + L"\\stencil\\" + std::wstring(name.begin(), name.end()) + L".png", &image.rgba, &image.width,
                   &image.height, &error)) {
        image = Prompts::Image{};
        LOG_INFO(kLog, "prompt pictures: no stencil glyph for \"%s\": the game's picture stays", name.c_str());
    }
    return image;
}

// One of the sprayed symbols in assets\button-icons\spray (tools\draw_spray_badges.ps1), read
// once; empty when it cannot be read.
const Prompts::Image& SpraySymbol(const wchar_t* name) {
    static std::mutex mutex;
    static std::map<std::wstring, Prompts::Image> images;
    std::lock_guard guard(mutex);
    if (const auto known = images.find(name); known != images.end()) {
        return known->second;
    }
    Prompts::Image& image = images[name];
    std::string error;
    const std::wstring& folder = IconFolder();
    if (folder.empty() || !Png::Read(folder + L"\\spray\\" + name, &image.rgba, &image.width, &image.height, &error)) {
        image = Prompts::Image{};
        LOG_WARN(kLog, "prompt pictures: spray\\%ls could not be read (%s): the game's picture stays", name, error.c_str());
    }
    return image;
}

// The white sprayed block of a key (spray\white\<key>.png: every key has one since 04/12/2026, so a
// key bound in the controls window keeps the sprayed look); the plain key icon when there is none.
const Prompts::Image* SprayKeyOr(const std::string& key) {
    if (!key.empty()) {
        const std::wstring name = L"white\\" + std::wstring(key.begin(), key.end()) + L".png";
        const std::wstring& folder = IconFolder();
        if (!folder.empty() && GetFileAttributesW((folder + L"\\spray\\" + name).c_str()) != INVALID_FILE_ATTRIBUTES) {
            const Prompts::Image& sprayed = SpraySymbol(name.c_str());
            if (sprayed.width != 0) {
                return &sprayed;
            }
        }
    }
    return IconOf(key);
}

// The prompt on the screen wants both halves of the touch pad (the game draws two fingerprints
// on its plate: "move the car" at the start of the game): the plate then shows the left half's
// key and the right half's (Cache::NewFrame decides, from the fingerprints drawn in a frame).
std::atomic<bool> g_two_fingers{false};

// The touch pad prompt wants a finger MOVED across the pad (the hand scanner): the game's swipe hint
// (a sprayed arrow across a touch pad plate) was drawn in the scene in the last 120 frames (about 1 to 2 seconds: a hint around the station, not a request
// for a drag; a press prompt right beside a scanning station would show the drag too, unproven either
// way until a scanner F8 mark: the Julgador, 07/12/2026). The HUD's
// plate then shows the finger key and the moving hand, like that hint (owner, 07/12/2026, at the
// scanner: "Simbolo errado, e T mais seta que nem o dali de tras"); else the press key alone.
std::atomic<bool> g_swipe{false};

const Prompts::Image* ScannerKeyIcon(bool xbox) {
    if (xbox) {
        return &SpraySymbol(L"white\\xbox_view.png");
    }
    return SprayKeyOr(Host::Gamepad::IconName(Host::Gamepad::Control::kFinger));
}

// How much brighter than white the painted symbols are sent. The game draws the scanner's plate
// dimmed (its pixel program multiplies the picture by a constant and the vertex colour): its own
// white dots reach about 60% on the screen, and a white block of ours came out grey, 138 of 255
// (owner, 26/11/2026: "deixa no tom branco, cinza fica dificil de enxergar"). 1.7 brings it to
// about 235, as white as the prompt's own text (225).
constexpr float kSymbolGain = 1.7f;

// A float in 0..some as a 16-bit float (round to nearest; tiny values become 0).
u16 HalfOf(float value) {
    if (!(value > 6.1e-5f)) {
        return 0;
    }
    u32 bits;
    std::memcpy(&bits, &value, 4);
    const s32 exponent = static_cast<s32>((bits >> 23) & 0xFF) - 127 + 15;
    if (exponent >= 31) {
        return 0x7BFF; // the largest half
    }
    u32 half = (static_cast<u32>(exponent) << 10) | ((bits >> 13) & 0x3FF);
    half += (bits >> 12) & 1; // round
    return static_cast<u16>(half);
}

// 8-bit levels as 16-bit float ones, the colour of the painted symbols (`mask`, level 0's coverage,
// halved along) multiplied by kSymbolGain. The format of every listed prompt picture, painted or
// not, so that a change of hands never makes its image anew.
void ToHalfLevels(std::vector<LevelPixels>& levels, std::vector<u8> mask) {
    for (size_t n = 0; n < levels.size(); ++n) {
        LevelPixels& level = levels[n];
        const size_t count = static_cast<size_t>(level.width) * level.height;
        if (n > 0 && !mask.empty()) { // the coverage of this level: the mean of four of the one above
            const u32 above_w = levels[n - 1].width, above_h = levels[n - 1].height;
            std::vector<u8> next(count);
            for (u32 y = 0; y < level.height; ++y) {
                for (u32 x = 0; x < level.width; ++x) {
                    u32 sum = 0;
                    for (u32 k = 0; k < 4; ++k) {
                        const u32 sx = std::min(above_w - 1, 2 * x + (k & 1)), sy = std::min(above_h - 1, 2 * y + (k >> 1));
                        sum += mask[static_cast<size_t>(sy) * above_w + sx];
                    }
                    next[static_cast<size_t>(y) * level.width + x] = static_cast<u8>(sum / 4);
                }
            }
            mask = std::move(next);
        }
        std::vector<u8> bytes(count * 8);
        for (size_t i = 0; i < count; ++i) {
            const float gain = mask.size() == count ? 1.0f + (kSymbolGain - 1.0f) * (mask[i] / 255.0f) : 1.0f;
            for (u32 c = 0; c < 4; ++c) {
                const float v = level.bytes[4 * i + c] / 255.0f * (c < 3 ? gain : 1.0f);
                const u16 h = HalfOf(v);
                std::memcpy(bytes.data() + 8 * i + 2 * c, &h, 2);
            }
        }
        level.bytes = std::move(bytes);
    }
}

// The levels of a listed prompt picture as 8-bit colour, for `family`, from the game's levels
// (`game`, blocks in row order). The keyboard and mouse or an Xbox-style controller: level 0 the
// game's decoded picture painted (or blank), the others made by halving it (each pixel the mean of
// four, colours weighed by alpha), and sets the painted flag. For Sony or when a replacement is
// missing, each of the game's levels is decoded as it is. The swipe on an Xbox-style controller
// is View held and the right stick pushed (host/gamepad.cpp).
std::vector<LevelPixels> PromptLevels8(const PromptPicture& p, u8 family, const Description& d,
                                       const std::vector<LevelPixels>& game, bool* painted, std::vector<u8>* mask);

std::vector<LevelPixels> PromptLevels(const PromptPicture& p, u8 family, const Description& d,
                                      const std::vector<LevelPixels>& game, bool* painted, bool half) {
    std::vector<u8> mask;
    std::vector<LevelPixels> out = PromptLevels8(p, family, d, game, painted, &mask);
    if (half) {
        ToHalfLevels(out, *painted ? std::move(mask) : std::vector<u8>{});
    }
    return out;
}

std::vector<LevelPixels> PromptLevels8(const PromptPicture& p, u8 family, const Description& d,
                                       const std::vector<LevelPixels>& game, bool* painted, std::vector<u8>* mask) {
    const bool bc3 = d.data_format == 37;
    std::vector<u8> rgba = Bc::DecodeLevel(game[0].bytes.data(), d.width, d.height, bc3);
    using Control = Host::Gamepad::Control;
    const bool xbox = family == kXboxFamily;
    bool paint = family != kSonyFamily;
    if (paint && p.paint == PromptPaint::kBlank) {
        const Prompts::Image* block = ScannerKeyIcon(xbox);
        const Prompts::Image& bare = SpraySymbol(xbox ? L"bare\\stick.png" : L"bare\\mouse.png");
        paint = block != nullptr && block->width != 0 && bare.width != 0;
        if (paint) {
            std::fill(rgba.begin(), rgba.end(), u8{0});
        }
    } else if (paint && (p.paint == PromptPaint::kDpadRadial || p.paint == PromptPaint::kDpadUp)) {
        paint = false;
        if (family == kKeyboardFamily) {
            struct Direction {
                Control control;
                u32 x, y;
            };
            constexpr Direction kRadial[] = {
                {Control::kUp, 127, 97}, {Control::kLeft, 95, 128},
                {Control::kDown, 127, 157}, {Control::kRight, 159, 128},
            };
            constexpr Direction kUp[] = {{Control::kUp, 27, 22}};
            const bool radial = p.paint == PromptPaint::kDpadRadial;
            const std::span<const Direction> directions =
                radial ? std::span<const Direction>(kRadial) : std::span<const Direction>(kUp);
            // Only the key's symbol, sprayed on the arm the game painted: a key cap pasted over it
            // let the game's arm show around it (owner, 04/12/2026: "ta ficando pra fora o antigo
            // desenho. Refaz essas setas pra ficar ... mais a par com o original").
            const u32 size = radial ? 24 : 14;
            for (const Direction& direction : directions) {
                const std::string name = Host::Gamepad::IconName(direction.control);
                const int arrow = name == "key_Up" ? 0 : name == "key_Right" ? 1 : name == "key_Down" ? 2 : name == "key_Left" ? 3 : -1;
                const Prompts::Image& glyph = arrow >= 0 ? Prompts::Image{} : StencilGlyph(name);
                if (arrow >= 0 || glyph.width != 0) {
                    Prompts::PaintArmSymbol(rgba, d.width, d.height, glyph, direction.x, direction.y, size, arrow);
                    paint = true;
                }
            }
        }
    } else if (paint && (p.paint == PromptPaint::kBadgeSideways || p.paint == PromptPaint::kBadgeShake)) {
        // The key's block over the orange, a third of each picture's side: lower right of the
        // sideways hand, lower left of each of the strip's three square pictures (Delsin stands
        // at the right of them; the strip's fourth place is empty). The drawing stays. The look:
        // local\handoff\work\secundario\badge-preview.png.
        const bool sideways = p.paint == PromptPaint::kBadgeSideways;
        const std::string key = xbox ? Host::Gamepad::XboxIconName(sideways ? Control::kCross : Control::kSquare)
                                     : Host::Gamepad::IconName(sideways ? Control::kSideways : Control::kShake);
        const Prompts::Image* badge = xbox ? IconOf(key) : SprayKeyOr(key);
        paint = badge != nullptr && badge->width != 0;
        if (paint) {
            const u32 side = d.height; // each picture is as high as the texture, and square
            const u32 pictures = sideways ? 1 : 3;
            for (u32 k = 0; k < pictures && (k + 1) * side <= d.width; ++k) {
                Prompts::PaintBadge(rgba, d.width, d.height, *badge, k * side + side * (sideways ? 60 : 6) / 100,
                                    side * 58 / 100, side * 36 / 100);
            }
        }
    } else if (paint && (p.paint == PromptPaint::kStencilText || p.paint == PromptPaint::kCircleSymbol)) {
        // No mask: the new symbol has the old one's colour and the game dims both alike.
        const Prompts::Image& glyph = StencilGlyph(family == kXboxFamily ? Host::Gamepad::XboxIconName(p.control)
                                                                         : Host::Gamepad::IconName(p.control));
        paint = glyph.width != 0 &&
                Prompts::RepaintSymbol(rgba, d.width, d.height,
                                       p.paint == PromptPaint::kStencilText ? Prompts::SymbolKind::kLight
                                                                            : Prompts::SymbolKind::kSaturated,
                                       glyph,
                                       // The game's square is drawn a little crooked; what stands for it too.
                                       p.paint == PromptPaint::kCircleSymbol && p.control == Control::kSquare ? 5.0 : 0.0);
    } else if (paint && p.paint == PromptPaint::kTouchPlate) {
        // The HUD's touch pad plate: the game shows it wherever the touch pad is PRESSED (drain a
        // source, start the scanner, a vent, back to the beach), with the fingerprint on it. The
        // key that presses the touch pad alone, no arrow (owner, 29/11/2026: the "T + arrow" showed
        // one direction "em todos os simbolos ... incluindo quando é só encostar no touchpad").
        // On the keyboard the key of the pad's left half, R by default: it is beside the moving
        // hand and the one the owner presses ("e o R, que era o botão que eu tava usando?",
        // 02/12/2026); Tab (the whole pad) when that half has no key.
        std::string key = xbox ? Host::Gamepad::XboxIconName(Control::kTouchPad)
                               : Host::Gamepad::IconName(Control::kTouchPadLeft);
        if (!xbox && key.empty()) {
            key = Host::Gamepad::IconName(Control::kTouchPad);
        }
        const Prompts::Image* block = key == "xbox_view" ? &SpraySymbol(L"white\\xbox_view.png") : SprayKeyOr(key);
        // Both halves at once (two fingerprints on the game's plate): the left half's key and the
        // right half's side by side; on an Xbox-style controller the d-pad's up and View, which
        // together are its two fingers (owner, 04/12/2026, at the car: "R n faz nada").
        const Prompts::Image* second = nullptr;
        if (g_two_fingers.load(std::memory_order_relaxed)) {
            if (xbox) {
                block = IconOf(Host::Gamepad::XboxIconName(Control::kUp));
                second = &SpraySymbol(L"white\\xbox_view.png");
            } else {
                block = SprayKeyOr(Host::Gamepad::IconName(Control::kTouchPadLeft));
                second = SprayKeyOr(Host::Gamepad::IconName(Control::kTouchPadRight));
            }
            if (block == nullptr || block->width == 0 || second == nullptr || second->width == 0) {
                block = key == "xbox_view" ? &SpraySymbol(L"white\\xbox_view.png") : SprayKeyOr(key);
                second = nullptr;
            }
        }
        // A swipe (the hand scanner): the finger key and the moving hand with its arrow, as on the
        // scene's swipe hint (kScannerPlate below).
        const Prompts::Image* bare = nullptr;
        if (second == nullptr && g_swipe.load(std::memory_order_relaxed)) {
            const Prompts::Image* finger = ScannerKeyIcon(xbox);
            const Prompts::Image& hand = SpraySymbol(xbox ? L"bare\\stick.png" : L"bare\\mouse.png");
            if (finger != nullptr && finger->width != 0 && hand.width != 0) {
                block = finger;
                bare = &hand;
            }
        }
        paint = block != nullptr && block->width != 0 && d.width == d.height;
        if (paint) {
            if (bare != nullptr) {
                Prompts::ComposeScannerPlate(rgba, d.width, *block, *bare, mask);
            } else {
                Prompts::ComposeScannerPlate(rgba, d.width, *block, second != nullptr ? *second : Prompts::Image{}, mask,
                                             second != nullptr);
            }
        }
    } else if (paint) {
        const Prompts::Image* block = ScannerKeyIcon(xbox);
        const Prompts::Image& bare = SpraySymbol(xbox ? L"bare\\stick.png" : L"bare\\mouse.png");
        paint = block != nullptr && block->width != 0 && bare.width != 0 && d.width == d.height;
        if (paint) {
            Prompts::ComposeScannerPlate(rgba, d.width, *block, bare, mask);
        }
    }
    *painted = paint;
    std::vector<LevelPixels> out;
    out.push_back(LevelPixels{d.width, d.height, std::move(rgba)});
    if (!paint) {
        for (size_t n = 1; n < game.size(); ++n) {
            out.push_back(LevelPixels{game[n].width, game[n].height,
                                      Bc::DecodeLevel(game[n].bytes.data(), game[n].width, game[n].height, bc3)});
        }
        return out;
    }
    while (out.size() < game.size()) {
        const LevelPixels& above = out.back();
        const u32 w = std::max(1u, above.width / 2), h = std::max(1u, above.height / 2);
        LevelPixels next{w, h, std::vector<u8>(4ull * w * h)};
        for (u32 y = 0; y < h; ++y) {
            for (u32 x = 0; x < w; ++x) {
                u32 sum[4] = {}, alpha = 0;
                for (u32 k = 0; k < 4; ++k) {
                    const u32 sx = std::min(above.width - 1, 2 * x + (k & 1)), sy = std::min(above.height - 1, 2 * y + (k >> 1));
                    const u8* px = above.bytes.data() + 4ull * (static_cast<u64>(sy) * above.width + sx);
                    for (u32 c = 0; c < 3; ++c) {
                        sum[c] += px[c] * px[3];
                    }
                    alpha += px[3];
                }
                u8* to = next.bytes.data() + 4ull * (static_cast<u64>(y) * w + x);
                for (u32 c = 0; c < 3; ++c) {
                    to[c] = static_cast<u8>(alpha != 0 ? sum[c] / alpha : 0);
                }
                to[3] = static_cast<u8>(alpha / 4);
            }
        }
        out.push_back(std::move(next));
    }
    return out;
}

// PromptLevels kept per picture (its content key), family and bindings (the keyboard's only: the
// finger key), so that going back to hands seen before is a copy, not a decode and a paint (review
// R5, 26/11/2026; written by the second session). About 2.8 MB for a 512x512 picture in 16-bit
// float; dropped all together past 24 (old bindings), so at most about 67 MB.
std::vector<LevelPixels> PromptLevelsKept(u64 key, const PromptPicture& p, u8 family, u32 bindings,
                                          const Description& d, const std::vector<LevelPixels>& game, bool* painted,
                                          bool* kept, bool half) {
    struct Kept {
        bool painted;
        std::vector<LevelPixels> levels;
    };
    static std::mutex mutex;
    static std::map<std::tuple<u64, u8, u32, bool>, Kept> kept_levels;
    // (the format too: 16-bit float or 8-bit levels: ninth review, R3)
    // (bindings: prompt_state_, the keyboard's bindings and, in its two lowest bits, whether the
    // prompt wants both halves of the touch pad or a swipe: those bits count for every family)
    const auto id = std::make_tuple(key, family, family == kKeyboardFamily ? bindings : bindings & 3u, half);
    {
        std::lock_guard guard(mutex);
        if (const auto found = kept_levels.find(id); found != kept_levels.end()) {
            *painted = found->second.painted;
            *kept = true;
            return found->second.levels;
        }
    }
    std::vector<LevelPixels> levels = PromptLevels(p, family, d, game, painted, half);
    *kept = false;
    std::lock_guard guard(mutex);
    if (kept_levels.size() >= 24) {
        kept_levels.clear();
    }
    kept_levels.emplace(id, Kept{*painted, levels});
    return levels;
}

// The family the prompt pictures are painted for: the test setting (icon_family), else the hands
// used last.
u8 PromptFamily(u8 family_last) {
    const std::wstring& family = Config::Get().icon_family;
    return family == L"keyboard" ? kKeyboardFamily
           : family == L"xbox"   ? kXboxFamily
           : family == L"sony"   ? kSonyFamily
                                 : family_last;
}

} // namespace

u64 CardBytes() {
    return g_card_bytes.load(std::memory_order_relaxed);
}

// A texture's pixels put in row order, by Cache::Straighten, on any thread: the part of sending
// it that needs no card (with Setup::later, a helper's work while the game goes on).
struct Cache::Straightened {
    std::atomic<u8> state{0}; // 0 queued, 1 being done, 2 done
    Gcn::TextureWords texture{};
    std::shared_ptr<Trace> trace;
    bool readable = false; // all its bytes were in mapped memory
    u64 total = 0;         // its bytes in the game's memory
    u64 marks[kMarkPhases] = {};
    std::vector<LevelPixels> pixels;
    u64 bytes = 0;  // of the pixels in row order
    double ms = 0;  // the time it took
    bool icon_candidate = false; // button icons: one the pictures may go into (IconCandidate)
    u64 icon_key = 0;            // and then its key (IconKey), from the bytes its pixels came from
    u64 prompt_key = 0;          // prompt_pictures: its key when its shape is one of kPromptPictures'
};

u8 Kind(const Gcn::TextureWords& texture) {
    const Description d = Describe(texture);
    const bool known_type = d.type == kTypeTwoDimensional || d.type == kTypeOneDimensional ||
                            d.type == kTypeCube || d.type == kTypeLayers || d.type == kTypeVolume ||
                            d.type == kTypeLineLayers;
    if (d.address == 0 || !known_type ||
        (d.arrangement != kArrangeRows && d.arrangement != kArrangeTiles) || d.first_level >= d.levels ||
        d.first_layer + d.layers > d.stored_layers ||
        LayoutOf(d.data_format, d.number_format).element_bytes == 0) {
        return Gcn::kTextureNone;
    }
    return d.type == kTypeOneDimensional ? Gcn::kTexture1D
           : d.type == kTypeLineLayers   ? Gcn::kTexture1DArray
           : d.type == kTypeVolume       ? Gcn::kTexture3D
           : d.type == kTypeCube         ? Gcn::kTextureCube
           : d.type == kTypeLayers       ? Gcn::kTextureArray
                                         : Gcn::kTexture2D;
}

Shape ShapeOf(const Gcn::TextureWords& texture) {
    const Description d = Describe(texture);
    Shape shape{};
    shape.address = d.address;
    shape.width = d.width;
    shape.height = d.height;
    shape.type = d.type;
    shape.data_format = d.data_format;
    shape.number_format = d.number_format;
    shape.first_layer = d.first_layer;
    shape.layers = d.layers;
    shape.first_level = d.first_level;
    shape.levels = d.levels;
    shape.format = LayoutOf(d.data_format, d.number_format).format;
    for (u32 i = 0; i < 4; ++i) {
        shape.select[i] = d.select[i];
    }
    return shape;
}

u64 ContentKey(const Gcn::TextureWords& texture) {
    const Description d = Describe(texture);
    const Layout layout = LayoutOf(d.data_format, d.number_format);
    if (layout.format == VK_FORMAT_UNDEFINED || d.levels == 0) {
        return 0;
    }
    const std::vector<Level> levels = LevelsOf(d, layout);
    if (levels.empty()) {
        return 0;
    }
    // The bytes Cache::PutInOrder reads (work.total), so the key is the one FindIcons logs.
    const u32 last_slices = d.type == kTypeVolume ? std::max(d.depth >> (levels.size() - 1), 1u) : d.stored_layers;
    const u64 total = levels.back().offset +
                      levels.back().size * (d.type == kTypeCube && d.padded && levels.size() > 1
                                                ? std::bit_ceil(d.stored_layers)
                                                : last_slices);
    return total <= kLargestTexture && Readable(d.address, total) ? IconKey(d.address, total) : 0;
}

Cache::Key Cache::KeyOf(const Gcn::TextureWords& t) {
    return Key{t.w[0], t.w[1] & 0x3FF0003F, t.w[2] & 0x0FFFFFFF, t.w[3], t.w[4] & 0x07FFFFFF, t.w[5]};
}

void TraceEvent(const Trace& trace, const char* event, u64 us, u64 frame, u64 descriptor, u64 detail) {
    LOG_INFO("tex.timeline", "%s us=%llu frame=%llu tex=%llu owner=%llu path=%s descriptor=%#llx address=%#llx "
                             "width=%u height=%u format=%u/%u detail=%llu",
             event, us, frame, trace.id, trace.owner, trace.path, descriptor, trace.address, trace.width, trace.height,
             trace.data_format, trace.number_format, detail);
}

std::shared_ptr<Trace> Cache::BeginTrace(const Gcn::TextureWords& texture, const char* path, u64 descriptor,
                                        u64 requested_at, u64 owner) {
    const Description d = Describe(texture);
    auto trace = std::make_shared<Trace>(Trace{++next_trace_, frame_, descriptor, d.address, owner, d.width, d.height,
                                               d.data_format, d.number_format, path});
    TraceEvent(*trace, "first_request", requested_at, frame_, descriptor);
    return trace;
}

void Cache::UseDrawTextures(std::span<const DrawTexture> textures) {
    for (const DrawTexture& binding : textures) {
        Trace& trace = *binding.trace;
        if (!trace.requested_by_draw) {
            trace.requested_by_draw = true;
            TraceEvent(trace, "first_draw_request", binding.requested_at, frame_, binding.descriptor);
        }
        draw_textures_.push_back(binding);
    }
}

void Cache::DrawResult(u64 draw, bool omitted) {
    for (auto it = draw_textures_.begin(); it != draw_textures_.end(); ++it) {
        Trace& trace = *it->trace;
        if (omitted) {
            if (it->waiting && std::none_of(draw_textures_.begin(), it, [&trace](const DrawTexture& other) {
                    return other.waiting && other.trace.get() == &trace;
                })) {
                TraceEvent(trace, "draw_omitted", Log::Microseconds(), frame_, it->descriptor, draw);
            }
        } else if (!trace.drawn && !it->waiting) {
            trace.drawn = true;
            TraceEvent(trace, "first_draw", Log::Microseconds(), frame_, it->descriptor, draw);
        }
    }
}

size_t Cache::Pending() const {
    const auto queued = std::count_if(slots_.begin(), slots_.end(), [](const auto& item) {
        return item.second.pending != nullptr;
    });
    return queued + std::count_if(flights_.begin(), flights_.end(), [](const Flight& flight) { return flight.busy; });
}

// A copy's staging memory goes back once the card is done with it: waiting for that when `wait`,
// else only when it is done already.
void Cache::Land(Flight& flight, bool wait) {
    const Host::Presenter::Graphics& g = *setup_.graphics;
    if (flight.busy) {
        const VkResult done = wait ? Vk::vkWaitForFences(g.device, 1, &flight.fence, VK_TRUE, UINT64_MAX)
                                   : Vk::vkGetFenceStatus(g.device, flight.fence);
        if (done != VK_SUCCESS) {
            return;
        }
        if (flight.trace) {
            TraceEvent(*flight.trace, "gpu_ready", Log::Microseconds(), frame_, flight.trace->descriptor);
            flight.trace.reset();
        }
        flight.busy = false;
    }
    if (flight.staging != VK_NULL_HANDLE) {
        Vk::vkDestroyBuffer(g.device, flight.staging, nullptr);
        flight.staging = VK_NULL_HANDLE;
    }
    if (flight.staging_memory != VK_NULL_HANDLE) {
        Vk::vkFreeMemory(g.device, flight.staging_memory, nullptr);
        flight.staging_memory = VK_NULL_HANDLE;
    }
    flying_bytes_ -= flight.bytes;
    flight.bytes = 0;
    flight.ring_bytes = 0; // its piece of the ring is free again
}

u64 Cache::Reserve(u64 bytes) {
    bytes = (bytes + 255) & ~255ull;
    if (ring_data_ == nullptr || bytes > kRingBytes / 4) {
        return ~0ull;
    }
    if (ring_head_ + bytes > kRingBytes) {
        ring_head_ = 0;
    }
    const u64 start = ring_head_, end = start + bytes;
    for (Flight& flight : flights_) { // copies still reading the piece: waited for
        if (flight.ring_bytes != 0 && flight.ring_offset < end && start < flight.ring_offset + flight.ring_bytes) {
            Land(flight, true);
        }
    }
    ring_head_ = end;
    return start;
}

void Cache::NewFrame() {
    ++frame_;
    frame_us_ = Log::Microseconds();
    new_this_frame_ = 0;
    options_this_frame_ = 0;
    // Two fingerprints drawn in the last frame: a prompt for both halves of the touch pad; one: a
    // plain press. None drawn: no prompt on the screen, the last answer stays (no picture is sent
    // again for nothing).
    if (fingers_this_frame_ >= 2 || fingers_this_frame_ == 1) {
        const bool two = fingers_this_frame_ >= 2;
        if (two != g_two_fingers.load(std::memory_order_relaxed)) {
            g_two_fingers.store(two, std::memory_order_relaxed);
            LOG_INFO(kLog, "prompt pictures: the touch pad prompt wants %s", two ? "both halves (two fingerprints drawn)" : "one press");
        }
    }
    fingers_this_frame_ = 0;
    const bool swipe = frame_ <= swipe_until_;
    if (swipe != g_swipe.load(std::memory_order_relaxed)) {
        g_swipe.store(swipe, std::memory_order_relaxed);
        LOG_INFO(kLog, "prompt pictures: the touch pad prompt wants %s", swipe ? "a swipe (the scene's swipe hint is drawn)" : "a press");
    }
    // button_icons_find_all: F10 (looked at once a frame, so a short press counts) arms the picture
    // search for 15 s (Send). Not F9: saving every texture of 3 frames takes a minute or more, and
    // F9 is the quick frame signature (renderer.cpp).
    if (Config::Get().button_icons_find && Config::Get().button_icons_find_all &&
        (GetAsyncKeyState(VK_F10) & 0x8000) != 0) {
        if (GetTickCount64() >= g_find_until.load(std::memory_order_relaxed)) {
            LOG_INFO(kLog, "button icons: F10, the pictures of the next 3 frames and the new ones of 15 s are saved");
            g_find_frames_until = frame_ + 3;
        }
        g_find_until.store(GetTickCount64() + 15000, std::memory_order_relaxed);
    }
    // Button icons: the hands used last and the bindings are taken once a frame, so that every look
    // at a texture in the frame agrees (Changed, Send). After a change, the glyph atlas is sent
    // again the next time a draw asks for it.
    // (icon_family forces it in a test run: the glyph atlas and the prompt pictures alike.)
    const u8 family = PromptFamily(static_cast<u8>(Host::Gamepad::IconFamily()));
    const bool keyboard = family == kKeyboardFamily;
    const u32 bindings = Host::Gamepad::BindingsVersion();
    if (four_times_seen_ && (family != icons_family_ || (keyboard && bindings != icons_bindings_))) {
        size_t matched = 0;
        for (const auto& slot : slots_) {
            matched += slot.second.four_times ? 1 : 0;
        }
        LOG_INFO(kLog, "button icons: %s: %zu glyph atlas texture(s) to be sent again with %s",
                 family == icons_family_ ? "the bindings changed"
                 : keyboard              ? "the keyboard and mouse used last"
                 : family == kXboxFamily ? "an Xbox-style controller used last"
                                         : "a Sony controller used last",
                 matched,
                 keyboard                ? "the icons of the bound keys"
                 : family == kXboxFamily ? "the Xbox-style icons"
                                         : "the game's own glyphs");
    }
    icons_family_ = family;
    icons_bindings_ = bindings;
    prompt_state_ = bindings * 4 + (g_two_fingers.load(std::memory_order_relaxed) ? 1 : 0) +
                    (g_swipe.load(std::memory_order_relaxed) ? 2 : 0);
    for (Flight& flight : flights_) {
        Land(flight, false);
    }
    if (frame_us_ - last_pending_sweep_us_ >= Timing::kPendingSweepUs) {
        last_pending_sweep_us_ = frame_us_;
        DropIdlePending();
    }
    if (frame_ % 600 == 0) { // how much the look for changed textures costs
        LOG_INFO(kLog, "texture checks in the last 600 frames: %llu marks made (%.0f a frame), %llu of them found a "
                       "change; %llu spared (the bytes were quiet)",
                 fingerprints_, static_cast<double>(fingerprints_) / 600.0, fingerprint_changes_, quiet_skips_);
        fingerprints_ = fingerprint_changes_ = quiet_skips_ = 0;
    }
}

bool Cache::Submit() {
    const Host::Presenter::Graphics& g = *setup_.graphics;
    Vk::vkEndCommandBuffer(commands_);
    VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    submit.commandBufferCount = 1;
    submit.pCommandBuffers = &commands_;
    Vk::vkResetFences(g.device, 1, &fence_);
    if (setup_.before_queue) {
        setup_.before_queue();
    }
    return Vk::vkQueueSubmit(g.queue, 1, &submit, fence_) == VK_SUCCESS &&
           Vk::vkWaitForFences(g.device, 1, &fence_, VK_TRUE, UINT64_MAX) == VK_SUCCESS;
}

bool Cache::Start(const Setup& setup) {
    frame_us_ = last_pending_sweep_us_ = Log::Microseconds();
    tracing_ = Config::Get().texture_timeline;
    tracing_slots_ = Config::Get().moment_texture_slots;
    if (tracing_ && setup.graphics->timestamp_period > 0.0f) {
        LOG_INFO("tex.timeline", "card_clock period_ns=%.6f", setup.graphics->timestamp_period);
    }
    setup_ = setup;
    if (Config::Get().button_icons) { // the icons' folder is looked for here, before any helper thread asks
        if (IconFolder().empty()) {
            LOG_WARN(kLog, "button icons: no assets\\button-icons with the project or next to the program: the "
                           "game's own button glyphs are shown (at 4x)");
        } else {
            LOG_INFO(kLog, "button icons from %ls, shown while the keyboard and mouse are used last; the glyph "
                           "atlas goes to the card at 4x", IconFolder().c_str());
        }
    }
    const Host::Presenter::Graphics& g = *setup_.graphics;
    VkCommandBufferAllocateInfo allocate{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    allocate.commandPool = setup_.pool;
    allocate.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    allocate.commandBufferCount = 1;
    VkFenceCreateInfo fence{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    if (Vk::vkAllocateCommandBuffers(g.device, &allocate, &commands_) != VK_SUCCESS ||
        Vk::vkCreateFence(g.device, &fence, nullptr, &fence_) != VK_SUCCESS) {
        LOG_ERROR(kLog, "the texture cache could not be set up");
        return false;
    }
    for (Flight& flight : flights_) {
        if (Vk::vkAllocateCommandBuffers(g.device, &allocate, &flight.commands) != VK_SUCCESS ||
            Vk::vkCreateFence(g.device, &fence, nullptr, &flight.fence) != VK_SUCCESS) {
            LOG_ERROR(kLog, "the texture cache could not be set up");
            return false;
        }
    }
    // The staging ring (Reserve); without it every copy makes a staging buffer of its own.
    VkBufferCreateInfo ring{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    ring.size = kRingBytes;
    ring.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
    ring.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    if (Vk::vkCreateBuffer(g.device, &ring, nullptr, &ring_) == VK_SUCCESS) {
        VkMemoryRequirements needs{};
        Vk::vkGetBufferMemoryRequirements(g.device, ring_, &needs);
        VkMemoryAllocateInfo memory{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        memory.allocationSize = needs.size;
        memory.memoryTypeIndex = MemoryType(g, needs.memoryTypeBits,
                                            VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        void* data = nullptr;
        if (memory.memoryTypeIndex != ~0u &&
            Vk::vkAllocateMemory(g.device, &memory, nullptr, &ring_memory_) == VK_SUCCESS &&
            Vk::vkBindBufferMemory(g.device, ring_, ring_memory_, 0) == VK_SUCCESS &&
            Vk::vkMapMemory(g.device, ring_memory_, 0, VK_WHOLE_SIZE, 0, &data) == VK_SUCCESS) {
            ring_data_ = static_cast<u8*>(data);
        } else {
            LOG_WARN(kLog, "no staging ring: every texture copy makes a staging buffer of its own");
            Vk::vkDestroyBuffer(g.device, ring_, nullptr);
            ring_ = VK_NULL_HANDLE;
        }
    }
    // The stand-in: one white pixel.
    VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    Vk::vkBeginCommandBuffer(commands_, &begin);
    std::vector<LevelPixels> white(1);
    white[0] = LevelPixels{1, 1, {255, 255, 255, 255}};
    VkImageView view = VK_NULL_HANDLE;
    VkBuffer staging = VK_NULL_HANDLE;
    VkDeviceMemory staging_memory = VK_NULL_HANDLE;
    std::vector<LevelPixels> zero(1);
    zero[0] = LevelPixels{1, 1, {0}};
    VkImageView integer_view = VK_NULL_HANDLE;
    VkBuffer integer_staging = VK_NULL_HANDLE;
    VkDeviceMemory integer_staging_memory = VK_NULL_HANDLE;
    VkImageView volume_view = VK_NULL_HANDLE;
    VkBuffer volume_staging = VK_NULL_HANDLE;
    VkDeviceMemory volume_staging_memory = VK_NULL_HANDLE;
    const bool created =
        CreateImage(g, commands_, VK_FORMAT_R8G8B8A8_UNORM, white, 1, 0, 0, 1, VkComponentMapping{}, &view,
                    Staging{VK_NULL_HANDLE, 0, nullptr, &staging, &staging_memory}) &&
        CreateImage(g, commands_, VK_FORMAT_R8G8B8A8_UNORM, white, 1, 0, 0, 1, VkComponentMapping{},
                    &volume_view, Staging{VK_NULL_HANDLE, 0, nullptr, &volume_staging, &volume_staging_memory}, 1) &&
        CreateImage(g, commands_, VK_FORMAT_R8_UINT, zero, 1, 0, 0, 1, VkComponentMapping{}, &integer_view,
                    Staging{VK_NULL_HANDLE, 0, nullptr, &integer_staging, &integer_staging_memory});
    if (!created || !Submit()) {
        LOG_ERROR(kLog, "the stand-in textures could not be made");
        return false;
    }
    stand_in_view_ = view;
    stand_in_volume_view_ = volume_view;
    Vk::vkDestroyBuffer(g.device, staging, nullptr);
    Vk::vkFreeMemory(g.device, staging_memory, nullptr);
    Vk::vkDestroyBuffer(g.device, integer_staging, nullptr);
    Vk::vkFreeMemory(g.device, integer_staging_memory, nullptr);
    Vk::vkDestroyBuffer(g.device, volume_staging, nullptr);
    Vk::vkFreeMemory(g.device, volume_staging_memory, nullptr);
    std::vector<VkDescriptorImageInfo> volumes(Gcn::kVolumeTextureSlots);
    for (VkDescriptorImageInfo& image : volumes) {
        image.imageView = volume_view;
        image.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    }
    VkWriteDescriptorSet volume_write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    volume_write.dstSet = setup_.descriptor_set;
    volume_write.dstBinding = 3;
    volume_write.descriptorCount = Gcn::kVolumeTextureSlots;
    volume_write.descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
    volume_write.pImageInfo = volumes.data();
    Vk::vkUpdateDescriptorSets(g.device, 1, &volume_write, 0, nullptr);

    VkSamplerCreateInfo plain{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    plain.magFilter = VK_FILTER_LINEAR;
    plain.minFilter = VK_FILTER_LINEAR;
    plain.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
    plain.maxLod = VK_LOD_CLAMP_NONE;
    VkSampler sampler = VK_NULL_HANDLE;
    if (Vk::vkCreateSampler(g.device, &plain, nullptr, &sampler) != VK_SUCCESS) {
        return false;
    }
    std::vector<VkDescriptorImageInfo> images(Gcn::kTextureSlots);
    for (VkDescriptorImageInfo& image : images) {
        image.imageView = view;
        image.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    }
    std::vector<VkDescriptorImageInfo> samplers(Gcn::kSamplerSlots);
    for (VkDescriptorImageInfo& entry : samplers) {
        entry.sampler = sampler;
    }
    stand_in_integer_view_ = integer_view;
    std::vector<VkDescriptorImageInfo> integers(Gcn::kIntegerTextureSlots);
    for (VkDescriptorImageInfo& image : integers) {
        image.imageView = integer_view;
        image.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    }
    VkWriteDescriptorSet writes[3] = {};
    writes[2].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    writes[2].dstSet = setup_.descriptor_set;
    writes[2].dstBinding = 2;
    writes[2].descriptorCount = Gcn::kIntegerTextureSlots;
    writes[2].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
    writes[2].pImageInfo = integers.data();
    writes[0].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    writes[0].dstSet = setup_.descriptor_set;
    writes[0].dstBinding = 0;
    writes[0].descriptorCount = Gcn::kTextureSlots;
    writes[0].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
    writes[0].pImageInfo = images.data();
    writes[1] = writes[0];
    writes[1].dstBinding = 1;
    writes[1].descriptorCount = Gcn::kSamplerSlots;
    writes[1].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLER;
    writes[1].pImageInfo = samplers.data();
    Vk::vkUpdateDescriptorSets(g.device, 3, writes, 0, nullptr);
    return true;
}

// The flat slots the cache gives out: every one the programs' array has, or fewer in a test run
// (texture_slots).
u32 FlatSlots() {
    const u32 test = Config::Get().texture_slots;
    return test >= 64 && test < Gcn::kTextureSlots ? test : Gcn::kTextureSlots;
}

u32 Cache::FlatCapacity() const {
    return FlatSlots() - 1;
}

void Cache::WriteSlot(u32 binding, u32 slot, VkImageView view, VkImageLayout layout, const char* owner,
                      const Gcn::TextureWords* texture) {
    VkDescriptorImageInfo image{};
    image.imageView = view;
    image.imageLayout = layout;
    VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    write.dstSet = setup_.descriptor_set;
    write.dstBinding = binding;
    write.dstArrayElement = slot;
    write.descriptorCount = 1;
    write.descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
    write.pImageInfo = &image;
    Vk::vkUpdateDescriptorSets(setup_.graphics->device, 1, &write, 0, nullptr);
    if (tracing_slots_) {
        slot_writes_[{binding, slot}] = SlotWrite{view, layout, ++slot_write_serial_,
                                                 texture != nullptr ? KeyOf(*texture) : Key{}, owner};
    }
}

void Cache::ReplaceView(u32 slot, VkImageView view, VkImageLayout layout, bool integer) {
    WriteSlot(integer ? 2 : 0, slot, view, layout, "target");
}

std::string Cache::DescribeBinding(const Gcn::TextureWords& texture, u32 encoded_slot, u8 kind) const {
    const Key key = KeyOf(texture);
    const auto found = slots_.find(key);
    const Entry* entry = found != slots_.end() ? &found->second : nullptr;
    const char* state = entry == nullptr                 ? "absent"
                        : entry->no_room                ? "no_room"
                        : entry->pending                ? "pending"
                        : entry->upload_failed          ? "upload_failed"
                        : entry->refresh_failed_us != 0 ? "refresh_failed"
                        : entry->image != VK_NULL_HANDLE ? "resident"
                        : entry->slot != 0              ? "image_missing"
                                                        : "no_image";
    const u32 binding = kind == Gcn::kTextureUint ? 2 : kind == Gcn::kTexture3D ? 3 : 0;
    const u32 slot = encoded_slot & (Gcn::kSlotFourTimes - 1);
    const auto written = slot_writes_.find({binding, slot});
    const VkImageView stand_in = binding == 2 ? stand_in_integer_view_ : binding == 3 ? stand_in_volume_view_
                                                                                  : stand_in_view_;
    const SlotWrite fill{stand_in, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, 0, {}, "stand_in"};
    const SlotWrite& current = written != slot_writes_.end() ? written->second : fill;
    const bool texture_owner = current.key != Key{};
    const auto& owner_key = current.key;
    char line[640];
    std::snprintf(line, sizeof(line),
                  "kind=%u encoded=%#x binding=%u slot=%u key=%08x/%08x/%08x/%08x/%08x/%08x "
                  "entry=%s entry_slot=%u checked_frame=%llu age_us=%llu "
                  "owner=%s owner_key=%08x/%08x/%08x/%08x/%08x/%08x key_match=%s "
                  "view=%p layout=%u write_serial=%llu",
                  kind, encoded_slot, binding, slot, key[0], key[1], key[2], key[3], key[4], key[5],
                  state, entry != nullptr ? entry->slot : 0, entry != nullptr ? entry->checked : 0,
                  entry != nullptr && entry->checked_us != 0 ? frame_us_ - entry->checked_us : 0,
                  kind == Gcn::kTextureNone ? "shader_zero" : current.owner,
                  owner_key[0], owner_key[1], owner_key[2], owner_key[3], owner_key[4], owner_key[5],
                  texture_owner ? (key == owner_key ? "yes" : "NO") : "n/a",
                  reinterpret_cast<void*>(current.view), static_cast<u32>(current.layout), current.serial);
    return line;
}

// A flat slot for a view comes from the same ones the textures use: one a texture gave back, a
// new one, or, when all are taken, one of those Evict frees (as PlainSlot does for a texture).
// Until 26/11/2026 only new ones were taken: once the slots had run out for the first time (about
// nine minutes into a long session) every picture read for the first time got the stand-in for
// the rest of the run (the minimap when the game first shows it: white).
u32 Cache::AddView(VkImageView view, VkImageLayout layout, bool integer) {
    u32 slot = 0;
    if (integer) {
        slot = next_integer_slot_ < Gcn::kIntegerTextureSlots ? next_integer_slot_++ : 0;
    } else if (Config::Get().texture_views_old) { // test: as before 26/11/2026, only a slot never used
        slot = next_slot_ < FlatSlots() ? next_slot_++ : 0;
    } else {
        if (free_slots_.empty() && next_slot_ >= FlatSlots()) {
            Evict(false);
        }
        if (!free_slots_.empty()) {
            slot = free_slots_.back();
            free_slots_.pop_back();
            if (++views_reused_ <= 4 || views_reused_ % 256 == 0) {
                LOG_INFO(kLog, "a view of a picture the game draws took a slot a texture gave back (%u so far)",
                         views_reused_);
            }
        } else if (next_slot_ < FlatSlots()) {
            slot = next_slot_++;
        }
    }
    if (slot == 0) { // the renderer asks again in a later frame
        ++views_refused_;
        if (views_refused_ <= 4 || views_refused_ % 256 == 0) {
            LOG_WARN(kLog, "no %s slot left for a view of a picture the game draws: it reads as the stand-in (%u so far)",
                     integer ? "integer texture" : "texture", views_refused_);
        }
        return 0;
    }
    view_slots_ += integer ? 0 : 1;
    ReplaceView(slot, view, layout, integer);
    return slot;
}

bool Cache::ViewSlotFree(bool integer) const {
    return integer ? next_integer_slot_ < Gcn::kIntegerTextureSlots : !free_slots_.empty() || next_slot_ < FlatSlots();
}

// Whether the texture's bytes in the game's memory are no longer what was sent to the card.
// Looked at once per frame; the answer stays "changed" until the texture is sent again. A texture
// looked at in the last quiet_frames frames whose bytes nothing has reached since (Setup::quiet)
// is not read again: in the city about 1,650 textures a frame, of which about 8 had changed
// (19/11/2026). A first write into a quiet part, made in the middle of a frame, is then seen by
// the look at the memory at that frame's end: its texture is sent again one frame later.
bool Cache::Changed(Entry& entry) {
    if (entry.image == VK_NULL_HANDLE) {
        return false;
    }
    if (entry.refresh_failed_us != 0) {
        // Keep the previous image alive and in use. The next attempt must happen even if no page
        // has been written since the failed attempt.
        if (Timing::TextureRetryDue(frame_us_, entry.refresh_failed_us)) {
            return true;
        }
        MarkChecked(entry);
        return false;
    }
    // Button icons: the glyph atlas was sent for other hands (with the icons, or with the game's own
    // glyphs), or with icons of other bindings: sent again, whatever its bytes say.
    if (entry.four_times &&
        (entry.icons_family != icons_family_ ||
         (icons_family_ == kKeyboardFamily && entry.icons_bindings != icons_bindings_))) {
        return true;
    }
    // Prompt pictures, the same way: sent for other hands, or (for the keyboard) other bindings (the
    // finger key rebound in the F1 window): sent again for the hands in use now (owner, 26/11/2026:
    // a short reload is fine, a wrong picture staying is not).
    if (entry.prompt_picture) {
        const u8 family = PromptFamily(icons_family_);
        if (entry.prompt_family != family || (family == kKeyboardFamily && entry.icons_bindings != icons_bindings_) ||
            (entry.prompt_plate && entry.prompt_state != prompt_state_)) {
            return true;
        }
    }
    if (entry.checked == frame_) {
        return false;
    }
    // Found changed earlier in this frame and not sent yet: the same answer, without reading its
    // bytes again (SteadySlot, Replaces and PlainSlot each ask; eleventh review, R1).
    if (entry.changed_frame == frame_) {
        return true;
    }
    if (setup_.quiet && setup_.quiet(entry.address, entry.bytes, frame_ - entry.checked)) {
        MarkChecked(entry);
        ++quiet_skips_;
        return false;
    }
    const u32 phase = static_cast<u32>(frame_ % kMarkPhases);
    ++fingerprints_;
    if (!Readable(entry.address, entry.bytes) ||
        Fingerprint(entry.address, entry.bytes, phase) == entry.marks[phase]) {
        MarkChecked(entry);
        return false;
    }
    ++fingerprint_changes_;
    entry.changed_frame = frame_;
    return true;
}

Cache::Entry* Cache::Find(const Key& key) {
    u64 hash = 0xCBF29CE484222325ull;
    for (u32 word : key) {
        hash = (hash ^ word) * 0x100000001B3ull;
    }
    Remembered& memo = remembered_[(hash ^ (hash >> 29)) % remembered_.size()];
    if (memo.entry != nullptr && memo.key == key) {
        return memo.entry;
    }
    const auto found = slots_.find(key);
    if (found == slots_.end()) {
        return nullptr;
    }
    memo = Remembered{key, &found->second};
    return &found->second;
}

// A texture asked for once and never again keeps its slot and its pixels in row order while it
// waits (Finish): after the idle limit both are let go. Its slot still shows what it showed before
// (the stand-in): nothing was sent to it.
void Cache::DropIdlePending() {
    bool dropped = false;
    for (auto it = slots_.begin(); it != slots_.end();) {
        const Entry& entry = it->second;
        if (entry.pending != nullptr && Timing::TextureIdle(frame_us_, entry.checked_us)) {
            (entry.volume ? free_volume_slots_ : free_slots_).push_back(entry.slot);
            ++structure_; // gpu_wide_memo: an entry may go (Structure)
            it = slots_.erase(it);
            dropped = true;
        } else {
            ++it;
        }
    }
    if (dropped) {
        remembered_.fill({}); // it points into entries that may be gone
    }
}

bool Cache::Where(const Gcn::TextureWords& texture, u64* address, u64* bytes) {
    const Entry* entry = Find(KeyOf(texture));
    if (entry == nullptr) {
        return false;
    }
    *address = entry->address;
    *bytes = entry->bytes;
    return true;
}

bool Cache::RetryDue(const Entry& entry) const {
    return (entry.no_room || entry.upload_failed) && Timing::TextureRetryDue(frame_us_, entry.checked_us);
}

bool Cache::Known(const Gcn::TextureWords& texture) {
    Entry* entry = Find(KeyOf(texture));
    // A pending one still has to be sent: that uses the queue and the descriptor set.
    return entry != nullptr && entry->pending == nullptr && !Changed(*entry) && !RetryDue(*entry);
}

bool Cache::Replaces(const Gcn::TextureWords& texture) {
    Entry* entry = Find(KeyOf(texture));
    return entry != nullptr && Changed(*entry);
}

void Cache::Evict(bool volume) {
    const Host::Presenter::Graphics& g = *setup_.graphics;
    // Past the allowance (what the card has room for, SetBudget) the textures not asked for in the
    // last few seconds may go too, oldest first: an 8 GB card filled up in the owner's session of
    // 05/12/2026 while only those idle for 10 s could go (gpu_texture_budget_mb=2048: as before).
    const bool over_budget = resident_bytes_ > budget_;
    const u32 limit = volume ? Gcn::kVolumeTextureSlots : FlatSlots();
    const bool slots_out = (volume ? next_volume_slot_ : next_slot_) >= limit &&
                           (volume ? free_volume_slots_ : free_slots_).empty();
    // Each time costs a wait for the card: at most once a second for the allowance (the first city
    // run of 05/12/2026 let a few textures go 913 times in 150 s, one wait each).
    if (!slots_out && frame_us_ < evict_quiet_until_us_) {
        return;
    }
    std::vector<std::pair<u64, Key>> idle;
    for (const auto& [key, entry] : slots_) {
        if (entry.image != VK_NULL_HANDLE && entry.slot != 0 && entry.volume == volume &&
            (Timing::TextureIdle(frame_us_, entry.checked_us) ||
             (over_budget && frame_us_ - entry.checked_us > Timing::kTexturePressureIdleUs))) {
            idle.emplace_back(entry.checked_us, key);
        }
    }
    if (idle.empty()) {
        evict_quiet_until_us_ = frame_us_ + 1'000'000; // every texture is in use: not every new one looks
        return;
    }
    std::sort(idle.begin(), idle.end());
    // An eighth of the slots when they ran out; and, past the budget, as many as bring the
    // pixels kept an eighth under it (so that this does not come back with every new texture).
    size_t count = slots_out ? limit / 8 : 0;
    const u64 target = budget_ - budget_ / 8;
    u64 over = resident_bytes_ > budget_ ? resident_bytes_ - target : 0;
    for (size_t i = 0; i < idle.size() && over != 0; ++i) {
        const u64 bytes = slots_.find(idle[i].second)->second.bytes;
        over = over > bytes ? over - bytes : 0;
        count = std::max(count, i + 1);
    }
    count = std::min(count, idle.size());
    if (count == 0) {
        evict_quiet_until_us_ = frame_us_ + 1'000'000;
        return;
    }
    if (over_budget) {
        evict_quiet_until_us_ = frame_us_ + 1'000'000;
    }
    const u64 resident_before = resident_bytes_;
    // Nothing on the card may still read them. The renderer sends and waits for everything it
    // recorded before a texture is sent (Known), and none of these was used for a while; the
    // queue is waited for all the same.
    if (setup_.before_queue) {
        setup_.before_queue();
    }
    Vk::vkQueueWaitIdle(g.queue);
    std::vector<u32>& free = volume ? free_volume_slots_ : free_slots_;
    for (size_t i = 0; i < count; ++i) {
        const auto found = slots_.find(idle[i].second);
        Entry& entry = found->second;
        // The slot shows the stand-in until a new texture takes it.
        WriteSlot(volume ? 3 : 0, entry.slot, volume ? stand_in_volume_view_ : stand_in_view_,
                  VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, "stand_in");
        Vk::vkDestroyImageView(g.device, entry.view, nullptr);
        Vk::vkDestroyImage(g.device, entry.image, nullptr);
        GiveBackMemory(g, entry.memory); // the image is gone first: its piece may go to the next one
        resident_bytes_ -= std::min(resident_bytes_, entry.bytes);
        free.push_back(entry.slot);
        ++structure_; // gpu_wide_memo: an entry may go (Structure)
        slots_.erase(found);
    }
    // The textures that found no slot of this kind are tried again the next time a draw asks.
    for (auto it = slots_.begin(); it != slots_.end();) {
        ++structure_; // gpu_wide_memo: an entry may go (Structure)
        it = it->second.no_room && it->second.volume == volume ? slots_.erase(it) : std::next(it);
    }
    remembered_.fill({}); // it points into entries that may be gone
    given_back_ += static_cast<u32>(count);
    flat_given_back_ += volume ? 0 : static_cast<u32>(count);
    if (over_budget) {
        // Said at most every 10 s, summed.
        pressure_runs_ += 1;
        pressure_count_ += static_cast<u32>(count);
        pressure_bytes_ += resident_before - resident_bytes_;
        if (frame_us_ - pressure_said_us_ >= 10'000'000) {
            LOG_INFO(kLog, "%u textures (%llu MiB) let go in %u times to stay inside the card's allowance of %llu "
                           "MiB (now %llu MiB kept): none asked for in the last %.0f s",
                     pressure_count_, static_cast<unsigned long long>(pressure_bytes_ >> 20), pressure_runs_,
                     static_cast<unsigned long long>(budget_ >> 20), static_cast<unsigned long long>(resident_bytes_ >> 20),
                     Timing::kTexturePressureIdleUs / 1'000'000.0);
            pressure_said_us_ = frame_us_;
            pressure_runs_ = pressure_count_ = 0;
            pressure_bytes_ = 0;
        }
    } else {
        LOG_INFO(kLog, "%zu %s texture slots given back: no draw asked for their textures in the last %.0f s",
                 count, volume ? "three-dimensional" : "flat", Timing::kTextureIdleUs / 1'000'000.0);
    }
}

bool Cache::SteadyNow(const void* handle, u32 slot) {
    Entry& entry = *const_cast<Entry*>(static_cast<const Entry*>(handle));
    // As SteadySlot for a known entry (tracing and the icon search are never memoised).
    if (entry.pending != nullptr || entry.no_room || entry.upload_failed || entry.options_page || entry.four_times ||
        entry.prompt_picture || entry.slot != slot) {
        return false;
    }
    return !Changed(entry);
}

bool Cache::SteadySlot(const Gcn::TextureWords& texture, u32* slot) {
    static const bool on = Config::Get().gpu_texture_steady;
    if (!on || tracing_ || (Config::Get().button_icons_find && Config::Get().button_icons_find_all)) {
        return false;
    }
    Entry* entry = Find(KeyOf(texture));
    // As PlainSlot's way for a known entry, with the cases that do more than give its slot left out:
    // pending (Finish), no room (tried again), changed (sent again), the OPTIONS page's and the spray
    // can's notes.
    if (entry == nullptr || entry->pending != nullptr || entry->no_room || entry->upload_failed ||
        entry->options_page || entry->prompt_spray != 0 || entry->prompt_finger || entry->prompt_swipe ||
        Changed(*entry)) {
        return false;
    }
    *slot = entry->slot != 0 && four_times_seen_ && entry->four_times ? entry->slot | Gcn::kSlotFourTimes : entry->slot;
    return true;
}

u32 Cache::Slot(const Gcn::TextureWords& texture, bool may_wait, u64 descriptor, u32 binding) {
    const u64 requested_at = tracing_ ? Log::Microseconds() : 0;
    const u32 slot = PlainSlot(texture, may_wait, descriptor, requested_at);
    if (tracing_ && may_wait) {
        const Entry* entry = Find(KeyOf(texture));
        if (entry && entry->trace) {
            const DrawTexture use{entry->trace, descriptor, slot == kWaiting, requested_at, binding};
            UseDrawTextures(std::span(&use, 1));
            if (slot == 0) {
                draw_textures_.pop_back(); // this request reads the stand-in
            }
        }
    }
    if (!four_times_seen_ || slot == kWaiting || slot == 0) {
        return slot;
    }
    const Entry* entry = Find(KeyOf(texture));
    return entry != nullptr && entry->four_times ? slot | Gcn::kSlotFourTimes : slot;
}

u32 Cache::PlainSlot(const Gcn::TextureWords& texture, bool may_wait, u64 descriptor, u64 requested_at) {
    const Key key = KeyOf(texture);
    Entry* known = Find(key);
    LARGE_INTEGER frequency, start, end;
    const bool retry = known != nullptr && RetryDue(*known);
    if (retry) {
        ++structure_; // gpu_wide_memo: an entry may go (Structure)
        slots_.erase(key); // asked again: a slot may have been given back since
        remembered_.fill({});
        known = nullptr;
    }
    if (known != nullptr) {
        Entry& entry = *known;
        if (entry.pending != nullptr) {
            return Finish(entry, !may_wait);
        }
        const bool changed = Changed(entry);
        bool trace_upload = false;
        if (tracing_ && entry.trace && entry.image != VK_NULL_HANDLE && entry.owner_checked != frame_) {
            entry.owner_checked = frame_;
            const auto& trace = *entry.trace;
            const u64 owner = DebugMoment::TextureOwner(trace.address, trace.width, trace.height);
            if (owner != 0 && owner != trace.owner) {
                const u64 prior = trace.id;
                entry.trace = BeginTrace(texture, changed ? "cpu_inline" : "resident_reused",
                                         descriptor, requested_at, owner);
                if (!changed) {
                    TraceEvent(*entry.trace, "resident_reused", requested_at, frame_, descriptor, prior);
                }
                trace_upload = changed;
            }
        }
        if (changed) {
            QueryPerformanceFrequency(&frequency);
            QueryPerformanceCounter(&start);
            entry.refresh_failed_us = Upload(texture, entry.slot, &entry, trace_upload) ? 0 : frame_us_;
            MarkChecked(entry);
            ++refreshed_;
            if (Config::Get().gpu_watch_textures) {
                const Description d = Describe(texture);
                LOG_INFO(kLog, "watch textures, frame %llu: sent again %#llx (%ux%u, format %u/%u, %u level(s), "
                               "%llu bytes)",
                         frame_, d.address, d.width, d.height, d.data_format, d.number_format, d.levels,
                         entry.bytes);
            }
            QueryPerformanceCounter(&end);
            const double ms = static_cast<double>(end.QuadPart - start.QuadPart) * 1000.0 /
                              static_cast<double>(frequency.QuadPart);
            milliseconds_ += ms;
            ++split_.again;
            split_.again_ms += ms;
        }
        // button_icons_find_all: in the frames right after F9, every texture a draw uses is read
        // back once, also the ones on the card since long ago (the interface's sheets are sent when
        // the game starts, so a prompt on the screen is not a new picture).
        if (Config::Get().button_icons_find && Config::Get().button_icons_find_all && frame_ <= g_find_frames_until &&
            entry.image != VK_NULL_HANDLE && entry.view != stand_in_view_) {
            static std::unordered_set<u64> dumped;
            const Description d = Describe(texture);
            if (d.type != kTypeVolume && d.width >= 16 && d.height >= 16 && d.width <= 4096 && d.height <= 4096 &&
                dumped.insert(d.address).second) {
                const Layout layout = LayoutOf(d.data_format, d.number_format);
                if (setup_.before_queue) {
                    setup_.before_queue();
                }
                DumpLevels(*setup_.graphics, commands_, fence_, entry.image, layout.format, d.width, d.height, 1, d,
                           0);
            }
        }
        // The game's OPTIONS page on the screen: two of its own pictures drawn with in one frame
        // (the pause menu's F1 hint follows it, Host::Gamepad).
        if (entry.options_page && entry.options_frame != frame_) {
            entry.options_frame = frame_;
            if (++options_this_frame_ == 2) {
                Host::Gamepad::NoteOptionsPageDrawn();
            }
        }
        // The spray can's prompts on the screen: the keyboard's aim and its hint follow them
        // (Host::Gamepad::NoteSprayPrompt; owner, 28/11/2026).
        if (entry.prompt_spray != 0) {
            Host::Gamepad::NoteSprayPrompt(entry.prompt_spray == 1);
        }
        if (entry.prompt_swipe) {
            swipe_until_ = frame_ + 120;
        }
        if (entry.prompt_finger) {
            // The game draws both fingerprints in one draw (12 indices: two quads): counted by quads.
            fingers_this_frame_ += std::max(1u, draw_indices_ / 6);
        }
        return entry.slot;
    }
    QueryPerformanceFrequency(&frequency);
    const Description d = Describe(texture);
    ++kinds_[{d.data_format, d.number_format, d.arrangement, d.type}];
    Entry entry;
    const u64 owner = tracing_ ? DebugMoment::TextureOwner(d.address, d.width, d.height) : 0;
    if (tracing_) {
        entry.owner_checked = frame_;
    }
    const bool volume = Kind(texture) == Gcn::kTexture3D;
    u32& next = volume ? next_volume_slot_ : next_slot_;
    std::vector<u32>& free = volume ? free_volume_slots_ : free_slots_;
    const u32 limit = volume ? Gcn::kVolumeTextureSlots : FlatSlots();
    if (Kind(texture) != Gcn::kTextureNone && ((next >= limit && free.empty()) || resident_bytes_ > budget_)) {
        QueryPerformanceCounter(&start);
        Evict(volume);
        QueryPerformanceCounter(&end);
        ++split_.evictions;
        split_.evict_ms += static_cast<double>(end.QuadPart - start.QuadPart) * 1000.0 /
                           static_cast<double>(frequency.QuadPart);
    }
    if (Kind(texture) != Gcn::kTextureNone && (next < limit || !free.empty())) {
        const u32 slot = free.empty() ? next : free.back();
        // gpu_card_textures: the card puts its pixels in order, in the batch of the draw that asks
        // for it; nothing waits.
        // A prompt picture's shape goes the processor's way: its pixels may be painted (Send).
        if (may_wait && !volume && PromptShape(d) == nullptr) {
            QueryPerformanceCounter(&start);
            const bool sent = CardUpload(texture, slot, &entry, descriptor, requested_at);
            QueryPerformanceCounter(&end);
            const double ms = static_cast<double>(end.QuadPart - start.QuadPart) * 1000.0 /
                              static_cast<double>(frequency.QuadPart);
            milliseconds_ += ms;
            split_.card += sent ? 1 : 0;
            split_.card_ms += ms; // the ones the card turned down count their time here too
            if (sent) {
                if (free.empty()) {
                    ++next;
                } else {
                    free.pop_back();
                }
                entry.slot = slot;
                MarkChecked(entry);
                resident_bytes_ += entry.bytes;
                ++uploaded_;
                ++card_uploads_;
                slots_[key] = entry;
                return entry.slot;
            }
        }
        // The first new textures of a frame are sent here, as before: a texture whose descriptor
        // is new at every use (one written anew each frame) is then drawn every frame. Past
        // them (a scene's load) the rest goes to the helpers.
        // A tiny texture (the game's 1x1 fillers, mostly one-dimensional, which the card does not
        // take above) is put in order here at once: queued, its draws waited a frame for nothing
        // (20/11/2026, walking through the city: 78 of the 85 textures left to the helpers).
        const bool tiny = Config::Get().gpu_tiny_textures_here &&
                          static_cast<u64>(d.width) * d.height * std::max<u32>(1, d.stored_layers) <= kTinyTexels;
        if (may_wait && setup_.later && new_this_frame_++ >= kSentHerePerFrame && !tiny && !retry) {
            // Another thread puts its pixels in order; the slot is its own from now on (Finish).
            if (free.empty()) {
                ++next;
            } else {
                free.pop_back();
            }
            entry.slot = slot;
            entry.volume = volume;
            MarkChecked(entry);
            entry.pending = std::make_shared<Straightened>();
            entry.pending->texture = texture;
            if (tracing_) {
                entry.trace = BeginTrace(texture, "cpu_helper", descriptor, requested_at, owner);
                entry.pending->trace = entry.trace;
            }
            setup_.later([work = entry.pending] {
                u8 queued = 0;
                if (work->state.compare_exchange_strong(queued, 1, std::memory_order_acq_rel)) {
                    PutInOrder(*work);
                    work->state.store(2, std::memory_order_release);
                    work->state.notify_all();
                }
            });
            slots_[key] = entry;
            return kWaiting;
        }
        QueryPerformanceCounter(&start);
        if (tracing_) {
            entry.trace = BeginTrace(texture, "cpu_inline", descriptor, requested_at, owner);
        }
        if (Upload(texture, slot, &entry, tracing_)) {
            if (free.empty()) {
                ++next;
            } else {
                free.pop_back();
            }
            entry.slot = slot;
            entry.volume = volume;
            MarkChecked(entry);
            resident_bytes_ += entry.bytes;
            ++uploaded_;
        } else {
            entry.address = d.address;
            entry.volume = volume;
            entry.upload_failed = true;
            MarkChecked(entry);
            refused_ += retry ? 0 : 1;
        }
        QueryPerformanceCounter(&end);
        const double ms = static_cast<double>(end.QuadPart - start.QuadPart) * 1000.0 /
                          static_cast<double>(frequency.QuadPart);
        milliseconds_ += ms;
        ++split_.here;
        split_.here_ms += ms;
    } else {
        if (tracing_) {
            entry.trace = BeginTrace(texture, "unavailable", descriptor, requested_at, owner);
        }
        refused_ += retry ? 0 : 1; // counted once per texture, not once per try
        if (Kind(texture) == Gcn::kTextureNone && !retry) {
            LOG_WARN(kLog, "texture at %#llx (%ux%u, type %u, data format %u, number format %u, arrangement %u) "
                           "cannot be read here: it reads as zero",
                     d.address, d.width, d.height, d.type, d.data_format, d.number_format, d.arrangement);
        }
        if (Kind(texture) != Gcn::kTextureNone) {
            entry.no_room = true; // asked about again after the retry interval
            entry.volume = volume;
            MarkChecked(entry);
        }
        static bool warned = false; // the slots of that kind are all taken: the stand-in (white) is read
        if (!warned && Kind(texture) != Gcn::kTextureNone) {
            warned = true;
            LOG_WARN(kLog, "no texture slot left for the texture at %#llx (%s): it reads as the stand-in", d.address,
                     volume ? "three-dimensional" : "flat");
        }
    }
    slots_[key] = entry;
    return entry.slot;
}

u32 Cache::Finish(Entry& entry, bool finish) {
    MarkChecked(entry); // pending textures are active as long as draws still ask for them
    Straightened& work = *entry.pending;
    u8 state = work.state.load(std::memory_order_acquire);
    if (state != 2) {
        if (!finish) {
            return kWaiting;
        }
        u8 queued = 0;
        if (work.state.compare_exchange_strong(queued, 1, std::memory_order_acq_rel)) {
            PutInOrder(work); // no helper has begun it: done here
            work.state.store(2, std::memory_order_release);
        } else {
            while ((state = work.state.load(std::memory_order_acquire)) != 2) {
                work.state.wait(state, std::memory_order_acquire);
            }
        }
    }
    LARGE_INTEGER frequency, start, end;
    QueryPerformanceFrequency(&frequency);
    QueryPerformanceCounter(&start);
    const std::shared_ptr<Straightened> done = std::move(entry.pending);
    if (Send(*done, entry.slot, &entry)) {
        resident_bytes_ += entry.bytes;
        ++uploaded_;
    } else {
        (entry.volume ? free_volume_slots_ : free_slots_).push_back(entry.slot); // the stand-in is read
        entry.slot = 0;
        entry.upload_failed = true;
        entry.address = Describe(done->texture).address;
        ++refused_;
    }
    QueryPerformanceCounter(&end);
    const double ms = static_cast<double>(end.QuadPart - start.QuadPart) * 1000.0 / static_cast<double>(frequency.QuadPart);
    milliseconds_ += ms;
    ++split_.finished;
    split_.finished_ms += ms;
    return entry.slot;
}

// Layout::biased: each component, an unsigned number u of n bits standing for 2u/(2^n - 1) - 1,
// rewritten as the signed number of n bits that stands for the same value.
// Each possible input worked out once (A3-W, 27/11/2026: a biased texture sent again every frame
// in the city cost the walker 0.1 ms a frame in lround calls); the same numbers as before.
void MakeSigned(std::vector<u8>& bytes, u32 component_bytes) {
    if (component_bytes == 1) {
        static const std::array<u8, 256> table = [] {
            std::array<u8, 256> t{};
            for (u32 b = 0; b < 256; ++b) {
                const float value = static_cast<float>(b) / 255.0f * 2.0f - 1.0f;
                t[b] = static_cast<u8>(static_cast<s8>(std::lround(value * 127.0f)));
            }
            return t;
        }();
        for (u8& b : bytes) {
            b = table[b];
        }
        return;
    }
    static const std::vector<s16> table = [] {
        std::vector<s16> t(65536);
        for (u32 u = 0; u < 65536; ++u) {
            const float value = static_cast<float>(u) / 65535.0f * 2.0f - 1.0f;
            t[u] = static_cast<s16>(std::lround(value * 32767.0f));
        }
        return t;
    }();
    for (size_t i = 0; i + 1 < bytes.size(); i += 2) {
        u16 u;
        std::memcpy(&u, bytes.data() + i, 2);
        std::memcpy(bytes.data() + i, &table[u], 2);
    }
}

void Cache::PutInOrder(Straightened& work) {
    if (work.trace) {
        TraceEvent(*work.trace, "convert_start", Log::Microseconds(), work.trace->frame, work.trace->descriptor);
    }
    LARGE_INTEGER ticks, from, to;
    QueryPerformanceFrequency(&ticks);
    QueryPerformanceCounter(&from);
    const Description d = Describe(work.texture);
    const Layout layout = LayoutOf(d.data_format, d.number_format);
    const std::vector<Level> levels = LevelsOf(d, layout);
    const bool volume = d.type == kTypeVolume;
    const auto slices_of = [&](size_t n) {
        const u32 slices = d.depth >> n != 0 ? d.depth >> n : 1;
        return volume ? slices : d.stored_layers;
    };
    work.total = levels.back().offset +
                 levels.back().size * (d.type == kTypeCube && d.padded && levels.size() > 1
                                           ? std::bit_ceil(d.stored_layers)
                                           : slices_of(levels.size() - 1));
    work.readable = work.total <= kLargestTexture && Readable(d.address, work.total);
    if (!work.readable) {
        if (work.trace) {
            TraceEvent(*work.trace, "convert_failed", Log::Microseconds(), work.trace->frame, work.trace->descriptor);
        }
        LOG_WARN(kLog, "texture at %#llx (%ux%u, format %u, %u levels): its %llu bytes are not all "
                       "in mapped memory; the stand-in is used",
                 d.address, d.width, d.height, d.data_format, d.levels, work.total);
        return;
    }
    // What the bytes look like, taken before they are read: if the card's writes reach these
    // pages in between (nothing waits for them before a texture never seen), the marks are the
    // older ones, and the next frame's comparison sends the texture again.
    for (u32 phase = 0; phase < kMarkPhases; ++phase) {
        work.marks[phase] = Fingerprint(d.address, work.total, phase);
    }
    work.icon_candidate = IconCandidate(d);
    if (work.icon_candidate) {
        work.icon_key = IconKey(d.address, work.total);
    }
    if (PromptShape(d) != nullptr) {
        work.prompt_key = IconKey(d.address, work.total);
    }
    work.pixels.resize(levels.size());
    for (size_t n = 0; n < levels.size(); ++n) {
        LevelPixels& level = work.pixels[n];
        const u64 layer_bytes = static_cast<u64>(levels[n].columns) * levels[n].rows * layout.element_bytes;
        level.width = levels[n].width;
        level.height = levels[n].height;
        level.bytes.resize(layer_bytes * slices_of(n));
        for (u32 layer = 0; layer < slices_of(n); ++layer) {
            Straighten(d, layout, levels[n], layer, level.bytes.data() + layer_bytes * layer);
        }
        if (layout.biased) {
            MakeSigned(level.bytes, d.data_format == 2 || d.data_format == 5 || d.data_format == 12 ? 2 : 1);
        }
        work.bytes += level.bytes.size();
    }
    QueryPerformanceCounter(&to);
    if (work.trace) {
        TraceEvent(*work.trace, "convert_end", Log::Microseconds(), work.trace->frame, work.trace->descriptor, work.total);
    }
    work.ms = static_cast<double>(to.QuadPart - from.QuadPart) * 1000.0 / ticks.QuadPart;
}

bool Cache::Upload(const Gcn::TextureWords& texture, u32 slot, Entry* entry, bool trace_upload) {
    Straightened work;
    work.texture = texture;
    if (trace_upload) {
        work.trace = entry->trace;
    }
    PutInOrder(work);
    return Send(work, slot, entry);
}

// Taken: flat textures (plain or layered) of 4, 8 or 16 bytes an element, in rows or in 8x8
// tiles, that the renderer has room for in the batch being recorded. The rest go the usual way.
bool Cache::CardUpload(const Gcn::TextureWords& texture, u32 slot, Entry* entry, u64 descriptor,
                       u64 requested_at) {
    if (!setup_.card_upload || !setup_.card_fits || Config::Get().gpu_dump_textures != 0 ||
        Config::Get().gpu_dump_texture != 0 || (Config::Get().button_icons_find && Config::Get().button_icons_find_all)) {
        return false; // the test tools read textures back from what Send made
    }
    const Description d = Describe(texture);
    if ((d.type != kTypeTwoDimensional && d.type != kTypeLayers) ||
        (d.arrangement != kArrangeRows && d.arrangement != kArrangeTiles) || d.first_level >= d.levels ||
        d.first_layer + d.layers > d.stored_layers) {
        return false;
    }
    const Layout layout = LayoutOf(d.data_format, d.number_format);
    if (layout.format == VK_FORMAT_UNDEFINED || layout.biased ||
        (layout.element_bytes != 4 && layout.element_bytes != 8 && layout.element_bytes != 16)) {
        return false;
    }
    const std::vector<Level> levels = LevelsOf(d, layout);
    Setup::CardJob job;
    job.address = d.address;
    job.total = levels.back().offset + levels.back().size * d.stored_layers;
    job.element_bytes = layout.element_bytes;
    job.block = layout.blocks ? 4 : 1;
    job.tiled = d.arrangement == kArrangeTiles;
    job.layers = d.stored_layers;
    for (const Level& level : levels) {
        job.levels.push_back(Setup::CardLevel{level.width, level.height, level.columns, level.rows,
                                              level.stored_columns, level.offset, level.size});
        job.out_bytes += ((static_cast<u64>(level.columns) * level.rows * layout.element_bytes + 15) & ~15ull) *
                         d.stored_layers;
    }
    if (job.total > kLargestTexture || !Readable(d.address, job.total) || !setup_.card_fits(job)) {
        return false;
    }
    // Button icons: only the glyph atlas itself goes through Send (which enlarges it); every other
    // texture of its shape stays on this way. Sending them all through Send turned some black (the
    // soil of planters) and, with button_icons_find_all, the pause map white (owner, 21/11/2026).
    // button_icons_find only looks at a copy put in order for it.
    if (IconCandidate(d)) {
        const u64 key = IconKey(d.address, job.total);
        if (key == kAtlasKey && Config::Get().button_icons) {
            return false;
        }
        if (Config::Get().button_icons_find) {
            Straightened look;
            look.texture = texture;
            PutInOrder(look);
            if (look.readable && !look.pixels.empty()) {
                FindIcons(key, d, look.pixels[0].bytes.data());
            }
        }
    }
    const Host::Presenter::Graphics& g = *setup_.graphics;
    const VkComponentMapping mapping{Component(d.select[0]), Component(d.select[1]), Component(d.select[2]),
                                     Component(d.select[3])};
    VkImageView view = VK_NULL_HANDLE;
    LARGE_INTEGER frequency, made_from, made_to;
    QueryPerformanceFrequency(&frequency);
    QueryPerformanceCounter(&made_from);
    const bool made = CreateEmptyImage(g, layout.format, levels[0].width, levels[0].height, d.levels,
                                       d.stored_layers, d.first_level, d.first_layer, d.layers, mapping, &view,
                                       &entry->image, &entry->memory);
    QueryPerformanceCounter(&made_to);
    split_.image_ms += static_cast<double>(made_to.QuadPart - made_from.QuadPart) * 1000.0 /
                       static_cast<double>(frequency.QuadPart);
    if (!made) {
        return false;
    }
    job.image = entry->image;
    // What the bytes look like now. The card reads them when the batch runs, after the copies of
    // the pages the game wrote before then (the renderer has those pages asked about): a change
    // in between shows at the next frame's comparison, which sends the texture again.
    for (u32 phase = 0; phase < kMarkPhases; ++phase) {
        entry->marks[phase] = Fingerprint(d.address, job.total, phase);
    }
    if (tracing_) {
        entry->trace = BeginTrace(texture, "card_upload", descriptor, requested_at,
                                  DebugMoment::TextureOwner(d.address, d.width, d.height));
        job.trace = entry->trace;
    }
    setup_.card_upload(job);
    entry->address = d.address;
    entry->options_page = IsOptionsPagePicture(d, job.total);
    entry->bytes = job.total;
    entry->view = view;
    WriteSlot(0, slot, view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, "texture", &texture);
    bytes_ += job.out_bytes;
    LOG_DEBUG(kLog, "texture %u: %#llx, %ux%u, format %u/%u, arrangement %u, %u level(s), %llu bytes, put in row "
                    "order by the card",
              slot, d.address, d.width, d.height, d.data_format, d.number_format, d.arrangement, d.levels,
              job.total);
    return true;
}

bool Cache::Send(Straightened& work, u32 slot, Entry* entry) {
    straighten_ms_ += work.ms;
    bytes_ += work.bytes;
    if (!work.readable) {
        return false;
    }
    const Host::Presenter::Graphics& g = *setup_.graphics;
    const Description d = Describe(work.texture);
    const Layout layout = LayoutOf(d.data_format, d.number_format);
    const bool volume = d.type == kTypeVolume;
    std::vector<LevelPixels>& pixels = work.pixels;
    const u64 total = work.total;
    const auto& marks = work.marks;
    // Button icons: a candidate's own pixels go to button_icons_find; the glyph atlas goes to the
    // card at four times its size, with the icons of the hands used last (as this frame sees it):
    // the bound keys, the Xbox-style buttons, or (a Sony controller) the game's own glyphs.
    bool four_times = false;
    const u8 icons_family = icons_family_;
    if (work.icon_candidate) {
        if (Config::Get().button_icons_find) {
            FindIcons(work.icon_key, d, pixels[0].bytes.data());
        }
        four_times = Config::Get().button_icons && work.icon_key == kAtlasKey;
        if (four_times) {
            LevelPixels large{kAtlasCardSide, kAtlasCardSide, Enlarge(pixels[0].bytes.data(), d.width, d.height)};
            if (icons_family != kSonyFamily) {
                PaintIcons(icons_family, d.select, large.bytes.data());
            }
            pixels[0] = std::move(large);
            static u32 sent_logged = 0;
            if (sent_logged < 8) {
                ++sent_logged;
                LOG_INFO(kLog, "button icons: glyph atlas at %#llx sent at %ux%u, %s", d.address, kAtlasCardSide,
                         kAtlasCardSide,
                         icons_family == kKeyboardFamily ? "with the icons of the bound keys"
                         : icons_family == kXboxFamily   ? "with the Xbox-style icons"
                                                         : "with the game's own glyphs");
            }
        }
    }
    // Prompt pictures: one of the list's, sent as 8-bit colour, painted for the keyboard and mouse
    // or an Xbox-style controller, as the game has it for a Sony controller.
    bool prompt_rgba = false;
    const u8 prompt_family = PromptFamily(icons_family_);
    VkFormat format = layout.format;
    if (const PromptPicture* prompt = work.prompt_key != 0 ? PromptByKey(work.prompt_key) : nullptr;
        prompt != nullptr && !pixels.empty()) {
        LARGE_INTEGER paint_from, paint_to, paint_ticks;
        QueryPerformanceFrequency(&paint_ticks);
        QueryPerformanceCounter(&paint_from);
        bool painted = false, kept = false;
        const bool srgb_game = layout.format == VK_FORMAT_BC3_SRGB_BLOCK || layout.format == VK_FORMAT_BC1_RGBA_SRGB_BLOCK;
        pixels = PromptLevelsKept(work.prompt_key, *prompt, prompt_family, prompt_state_, d, pixels, &painted, &kept,
                                  !srgb_game);
        QueryPerformanceCounter(&paint_to);
        const bool srgb = layout.format == VK_FORMAT_BC3_SRGB_BLOCK || layout.format == VK_FORMAT_BC1_RGBA_SRGB_BLOCK;
        // 16-bit float, so that the painted symbols can be brighter than white (ToHalfLevels); an sRGB
        // picture of the game's (none of the four listed is) stays 8-bit sRGB, not brightened.
        format = srgb ? VK_FORMAT_R8G8B8A8_SRGB : VK_FORMAT_R16G16B16A16_SFLOAT;
        prompt_rgba = true;
        static u32 painted_logged = 0;
        if (painted_logged < 16) {
            ++painted_logged;
            LOG_INFO(kLog, "prompt pictures: %016llx at %#llx (%ux%u%s) sent as %s, %s, in %.1f ms%s",
                     static_cast<unsigned long long>(work.prompt_key), d.address, d.width, d.height, srgb ? ", sRGB" : "",
                     srgb ? "8-bit colour" : "16-bit float colour", !painted                      ? "the game's own picture"
                     : prompt_family == kXboxFamily ? "painted for an Xbox-style controller"
                                                    : "painted for the keyboard and mouse",
                     static_cast<double>(paint_to.QuadPart - paint_from.QuadPart) * 1000.0 / paint_ticks.QuadPart,
                     kept ? " (kept from before)" : "");
        }
    }
    LARGE_INTEGER ticks, from, to;
    QueryPerformanceFrequency(&ticks);
    QueryPerformanceCounter(&from);
    // The next flight of the ring: waited for only when the ring comes round to one the card
    // has not finished, or when too much staging memory is in flight.
    for (u32 n = 0; n < kFlights && flying_bytes_ > kMostFlyingBytes; ++n) {
        Land(flights_[(next_flight_ + n) % kFlights], true);
    }
    Flight& flight = flights_[next_flight_];
    next_flight_ = (next_flight_ + 1) % kFlights;
    Land(flight, true);
    if (flight.busy) {
        return false; // a failed fence wait did not retire the old upload
    }
    // Its pixels wait for the card in a piece of the staging ring, or in a buffer of their own.
    const u64 staging_bytes = StagingBytes(pixels);
    const u64 piece = Reserve(staging_bytes);
    Staging place{VK_NULL_HANDLE, 0, nullptr, &flight.staging, &flight.staging_memory};
    if (piece != ~0ull) {
        place = Staging{ring_, piece, ring_data_ + piece, nullptr, nullptr};
        flight.ring_offset = piece;
        flight.ring_bytes = (staging_bytes + 255) & ~255ull;
    }
    VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    Vk::vkResetCommandBuffer(flight.commands, 0);
    Vk::vkBeginCommandBuffer(flight.commands, &begin);
    const VkComponentMapping mapping{Component(d.select[0]), Component(d.select[1]),
                                     Component(d.select[2]), Component(d.select[3])};
    VkImageView view = VK_NULL_HANDLE;
    VkImage image = VK_NULL_HANDLE;
    MemoryPiece memory;
    const bool replaces = entry->image != VK_NULL_HANDLE &&
                          (entry->four_times != four_times || entry->prompt_rgba != prompt_rgba);
    const bool again = entry->image != VK_NULL_HANDLE && !replaces;
    const bool created =
        again ? SendPixels(g, flight.commands, entry->image, pixels, volume ? 1 : d.stored_layers,
                           volume ? d.depth : 0, true, place)
              : CreateImage(g, flight.commands, format, pixels, volume ? 1 : d.stored_layers, d.first_level,
                            volume ? 0 : d.first_layer, volume ? 1 : d.layers, mapping, &view, place,
                            volume ? d.depth : 0, &image, &memory);
    QueryPerformanceCounter(&to);
    prepare_ms_ += static_cast<double>(to.QuadPart - from.QuadPart) * 1000.0 / ticks.QuadPart;
    const bool ended = Vk::vkEndCommandBuffer(flight.commands) == VK_SUCCESS;
    u64 submitted_at = 0;
    if (created && ended) {
        if (setup_.before_queue) {
            setup_.before_queue();
        }
        // The earlier draws used the old view. Wait before transferring its descriptor to the new
        // image, but leave it in place if making or submitting the new image fails.
        if (!replaces || Vk::vkQueueWaitIdle(g.queue) == VK_SUCCESS) {
            VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
            submit.commandBufferCount = 1;
            submit.pCommandBuffers = &flight.commands;
            if (Vk::vkResetFences(g.device, 1, &flight.fence) == VK_SUCCESS) {
                submitted_at = work.trace ? Log::Microseconds() : 0;
                flight.busy = Vk::vkQueueSubmit(g.queue, 1, &submit, flight.fence) == VK_SUCCESS;
            }
        }
    }
    if (flight.staging != VK_NULL_HANDLE) {
        flight.bytes = staging_bytes;
        flying_bytes_ += flight.bytes;
    }
    if (!flight.busy) {
        Land(flight, false);
        if (created && view != VK_NULL_HANDLE) {
            Vk::vkDestroyImageView(g.device, view, nullptr);
        }
        if (image != VK_NULL_HANDLE) {
            Vk::vkDestroyImage(g.device, image, nullptr);
            GiveBackMemory(g, memory);
        }
        LOG_WARN(kLog, "texture at %#llx (%ux%u, format %u): the card did not take it", d.address,
                 d.width, d.height, d.data_format);
        return false;
    }
    if (work.trace) {
        flight.trace = work.trace;
        TraceEvent(*work.trace, "upload_submit", submitted_at, frame_, work.trace->descriptor);
    }
    if (!again) {
        WriteSlot(volume ? 3 : 0, slot, view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, "texture", &work.texture);
        if (replaces) {
            Vk::vkDestroyImageView(g.device, entry->view, nullptr);
            Vk::vkDestroyImage(g.device, entry->image, nullptr);
            GiveBackMemory(g, entry->memory);
        }
        entry->image = image;
        entry->view = view;
        entry->memory = memory;
    }
    entry->address = d.address;
    entry->options_page = IsOptionsPagePicture(d, total);
    entry->bytes = total;
    std::copy(std::begin(marks), std::end(marks), std::begin(entry->marks));
    entry->four_times = four_times;
    entry->prompt_rgba = prompt_rgba;
    entry->prompt_picture = work.prompt_key != 0 && PromptByKey(work.prompt_key) != nullptr;
    entry->prompt_spray = 0;
    if (const PromptPicture* p = entry->prompt_picture ? PromptByKey(work.prompt_key) : nullptr) {
        entry->prompt_spray = p->paint == PromptPaint::kBadgeSideways || p->paint == PromptPaint::kBadgeShake ? 1
                              : p->paint == PromptPaint::kStencilText && p->control == Host::Gamepad::Control::kR2 ? 2
                                                                                                                  : 0;
    }
    entry->prompt_family = prompt_family;
    entry->icons_family = icons_family;
    entry->icons_bindings = icons_bindings_;
    entry->prompt_state = prompt_state_;
    entry->prompt_finger = work.prompt_key == 0xb07dfb8be256189cull; // the fingerprint (core_common 1605)
    entry->prompt_swipe = work.prompt_key == 0x67c9f21d339deb12ull || // the swipe hint's plate and arrow
                          work.prompt_key == 0x36571df893abb648ull;  // (core_seaport 1065, 1070)
    if (const PromptPicture* p = entry->prompt_picture ? PromptByKey(work.prompt_key) : nullptr) {
        entry->prompt_plate = p->paint == PromptPaint::kTouchPlate;
    }
    four_times_seen_ = four_times_seen_ || four_times;
    if (Config::Get().gpu_dump_texture != 0 && Config::Get().gpu_dump_texture == d.address) {
        // Test runs: the texture's bytes as the game keeps them, each time it is sent.
        wchar_t name[96];
        std::swprintf(name, std::size(name), L"\\local\\captures\\tex-%llx-%llu.bin",
                      static_cast<unsigned long long>(d.address), static_cast<unsigned long long>(frame_));
        if (FILE* file = _wfopen((Config::Get().root_dir + name).c_str(), L"wb")) {
            std::fwrite(reinterpret_cast<const void*>(d.address), 1, static_cast<size_t>(total), file);
            std::fclose(file);
        }
    }
    if (Config::Get().gpu_dump_texture != 0 && Config::Get().gpu_dump_texture == d.address && !volume) {
        // Test runs: the levels of the chosen texture, whatever its type, for the layers asked for,
        // each time it is sent (a texture the game fills little by little is sent many times)
        // (gpu_dump_layer and the five after it: the six faces of a cube).
        for (u32 layer = Config::Get().gpu_dump_layer;
             layer < Config::Get().gpu_dump_layer + 6 && layer < d.stored_layers; ++layer) {
            if (setup_.before_queue) { // a test tool: it submits and waits
                setup_.before_queue();
            }
            DumpLevels(g, commands_, fence_, entry->image, layout.format, pixels[0].width, pixels[0].height,
                       static_cast<u32>(pixels.size()), d, layer);
        }
    }
    if (!again && d.padded && pixels.size() > 1 && d.type != kTypeTwoDimensional &&
        std::bit_ceil(d.stored_layers) != d.stored_layers) {
        LOG_INFO(kLog, "padded texture with levels and a layer count that is no power of two: %#llx, %ux%u, type "
                       "%u, format %u/%u, arrangement %u, %zu levels, %u layers",
                 d.address, d.width, d.height, d.type, d.data_format, d.number_format, d.arrangement, pixels.size(),
                 d.stored_layers);
    }
    if (again) {
        LOG_DEBUG(kLog, "texture %u: %#llx, %ux%u, sent again: the game changed it", slot, d.address, d.width,
                  d.height);
        return true;
    }
    // button_icons_find_all: every one-level picture (any format, compressed too) read back from
    // the card as local\captures\tex-*.png, to find the prompt pictures outside the glyph atlas.
    // Up to 4096 a side (2048 with several levels) and every layer of a stack (up to 8): the prompt
    // pictures are not all in one-level sheets. Only for 15 s after F9 (the player presses it just
    // before a prompt shows): saving every picture of the scene while it loads left the screen black.
    if (Config::Get().button_icons_find && Config::Get().button_icons_find_all &&
        GetTickCount64() < g_find_until.load(std::memory_order_relaxed) &&
        !volume &&
        (d.type == kTypeTwoDimensional || d.type == kTypeLayers) && !pixels.empty() && pixels[0].width >= 32 &&
        pixels[0].height >= 32 && pixels[0].width <= (pixels.size() == 1 ? 4096u : 2048u) &&
        pixels[0].height <= (pixels.size() == 1 ? 4096u : 2048u)) {
        static u32 found_dumped = 0; // the largest level only, also of pictures with several levels
        for (u32 layer = 0; layer < std::min(d.stored_layers, 8u) && found_dumped < 3000; ++layer) {
            ++found_dumped;
            if (setup_.before_queue) {
                setup_.before_queue();
            }
            DumpLevels(g, commands_, fence_, entry->image, layout.format, pixels[0].width, pixels[0].height, 1, d,
                       layer);
        }
    }
    // Cubes and stacks too (their last layer: the one a wrong count of stored layers shifts most).
    if (dumped_ < Config::Get().gpu_dump_textures && !volume && pixels.size() >= 3 && pixels[0].width >= 64 &&
        pixels[0].height >= 64) {
        ++dumped_;
        if (setup_.before_queue) { // a test tool: it submits and waits
            setup_.before_queue();
        }
        DumpLevels(g, commands_, fence_, entry->image, layout.format, pixels[0].width, pixels[0].height,
                   static_cast<u32>(pixels.size()), d, d.type == kTypeTwoDimensional ? 0 : d.stored_layers - 1);
    }
    LOG_DEBUG(kLog, "texture %u: %#llx, %ux%u, format %u/%u, arrangement %u, %u level(s), %llu bytes",
              slot, d.address, d.width, d.height, d.data_format, d.number_format, d.arrangement,
              d.levels, total);
    return true;
}

u32 Cache::KnownSamplerSlot(const Gcn::SamplerWords& words, bool compare, s32 bias) const {
    const u32 last = (compare ? 1u : 0u) | (static_cast<u32>(bias) << 1);
    const std::array<u32, 5> key{words.w[0], words.w[1], words.w[2], words.w[3], last};
    // The table in front of the map, then the map: one hash, at most one search.
    const u32 hash = (words.w[0] * 0x9E3779B1u) ^ (words.w[1] * 0x85EBCA6Bu) ^ (words.w[2] * 0xC2B2AE35u) ^
                     (words.w[3] * 0x27D4EB2Fu) ^ last;
    RememberedSampler& memo = remembered_samplers_[(hash ^ (hash >> 15)) % remembered_samplers_.size()];
    if (memo.slot != ~0u && memo.key == key) {
        return memo.slot;
    }
    const auto found = sampler_slots_.find(key);
    if (found == sampler_slots_.end()) {
        return kUnknownSampler;
    }
    memo = RememberedSampler{key, found->second};
    return found->second;
}

u32 Cache::SamplerSlot(const Gcn::SamplerWords& words, bool compare, s32 bias) {
    if (const u32 known = KnownSamplerSlot(words, compare, bias); known != kUnknownSampler) {
        return known;
    }
    const std::array<u32, 5> key{words.w[0], words.w[1], words.w[2], words.w[3],
                                 (compare ? 1u : 0u) | (static_cast<u32>(bias) << 1)};
    u32 slot = 0;
    if (next_sampler_slot_ < Gcn::kSamplerSlots) {
        const auto address_mode = [](u32 mode) {
            return mode == 0   ? VK_SAMPLER_ADDRESS_MODE_REPEAT
                   : mode == 1 ? VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT
                   : mode >= 6 ? VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER
                               : VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        };
        const u32 magnify = (words.w[2] >> 20) & 3, minify = (words.w[2] >> 22) & 3;
        const u32 between = (words.w[2] >> 26) & 3;
        const u32 anisotropy = (words.w[0] >> 9) & 7;
        VkSamplerCreateInfo info{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
        info.magFilter = (magnify & 1) != 0 ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
        info.minFilter = (minify & 1) != 0 ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
        info.mipmapMode = between == 2 ? VK_SAMPLER_MIPMAP_MODE_LINEAR : VK_SAMPLER_MIPMAP_MODE_NEAREST;
        info.addressModeU = address_mode(words.w[0] & 7);
        info.addressModeV = address_mode((words.w[0] >> 3) & 7);
        info.addressModeW = address_mode((words.w[0] >> 6) & 7);
        info.mipLodBias = static_cast<float>(static_cast<s32>(words.w[2] << 18) >> 18) / 256.0f +
                          static_cast<float>(bias) / 256.0f;
        info.mipLodBias = std::clamp(info.mipLodBias, -15.0f, 15.0f);
        info.anisotropyEnable = (magnify >= 2 || minify >= 2) && anisotropy != 0 ? VK_TRUE : VK_FALSE;
        info.maxAnisotropy = static_cast<float>(1u << (anisotropy > 4 ? 4 : anisotropy));
        info.minLod = static_cast<float>(words.w[1] & 0xFFF) / 256.0f;
        info.maxLod = between == 0 ? info.minLod : static_cast<float>((words.w[1] >> 12) & 0xFFF) / 256.0f;
        info.borderColor = VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK;
        if (compare) { // the GPU's numbering of the comparisons is Vulkan's
            info.compareEnable = VK_TRUE;
            info.compareOp = static_cast<VkCompareOp>((words.w[0] >> 12) & 7);
        }
        VkSampler sampler = VK_NULL_HANDLE;
        if (Vk::vkCreateSampler(setup_.graphics->device, &info, nullptr, &sampler) == VK_SUCCESS) {
            slot = next_sampler_slot_++;
            VkDescriptorImageInfo entry{};
            entry.sampler = sampler;
            VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
            write.dstSet = setup_.descriptor_set;
            write.dstBinding = 1;
            write.dstArrayElement = slot;
            write.descriptorCount = 1;
            write.descriptorType = VK_DESCRIPTOR_TYPE_SAMPLER;
            write.pImageInfo = &entry;
            Vk::vkUpdateDescriptorSets(setup_.graphics->device, 1, &write, 0, nullptr);
        }
    }
    sampler_slots_[key] = slot;
    return slot;
}

void Cache::LogReport() const {
    LOG_INFO(kLog, "textures: %zu seen, %u sent to the card (%u of them put in row order by the card) and %u sent "
                   "again after the game changed them (%llu MiB, %.0f ms), %u not usable; %zu samplers",
             slots_.size(), uploaded_, card_uploads_, refreshed_, bytes_ >> 20, milliseconds_, refused_,
             sampler_slots_.size());
    LOG_INFO(kLog, "  of those ms: %.0f putting pixels in row order, %.0f making images and staging buffers (with "
                   "waits for copies in flight) and copying the pixels there: %.0f making staging buffers, %.0f "
                   "copying pixels into them",
             straighten_ms_, prepare_ms_, g_staging_ms, g_fill_ms);
    for (const auto& [kind, count] : kinds_) {
        LOG_INFO(kLog, "  %u texture(s) of data format %u, number format %u, arrangement %u, type %u",
                 count, kind[0], kind[1], kind[2], kind[3]);
    }
}

} // namespace Gpu::Textures
