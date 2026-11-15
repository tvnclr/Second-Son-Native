// SPDX-License-Identifier: GPL-3.0-or-later
#include "gpu/textures.h"

#include <bit>
#include <cstring>

#include "base/log.h"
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
// * Layers. A cube map has six (+x, -x, +y, -y, +z, -z). In memory each level holds all its
//   layers one after the other; a cube whose sizes are padded to powers of two stores eight
//   layers in every level but the first (the layer count is padded too).
// * Data formats: 1 = 8 bits, 2 = 16, 3 = 8+8, 4 = 32, 5 = 16+16, 7 = 11+11+10 floats,
//   9 = 2+10+10+10, 10 = 8x4, 11 = 32+32, 12 = 16x4, 14 = 32x4, 35..41 = BC1..BC7 (4x4 pixel
//   blocks of 8 bytes for BC1 and BC4, 16 bytes for the others).
//   Number formats: 0 unsigned normalised, 1 signed normalised, 7 float, 9 sRGB.
// * Arrangements. 8: rows one after the other. 13 ("1D thin"): the picture is cut into tiles of
//   8x8 elements (pixels, or blocks for BC formats), the tiles follow one another row by row,
//   and inside a tile the 64 elements are stored in the order x0 y0 x1 y1 x2 y2 (the bits of the
//   element's place in the tile, interleaved, x's bit lowest).
// * Arrangement 14 ("2D thin"): the picture is cut into the same 8x8 tiles, but the tiles are
//   spread over the GPU's eight memory pipes and its banks so that neighbours lie in different
//   ones. An address is: the low 8 bits of the plain offset, then 3 bits of pipe, then the bank,
//   then the rest of the plain offset. The plain offset counts "macro tiles" row by row, and
//   inside a macro tile only the tiles of the same pipe and bank. Pipe and bank are XORs of
//   bits of the tile's column and row; how many banks, how many tile rows a bank has and how
//   wide a macro tile is depend on the element size. Only the first level is read here; the
//   smaller levels switch to arrangement 13 at a size this code does not work out.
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
constexpr u32 kTypeOneDimensional = 8;
constexpr u32 kTypeTwoDimensional = 9;
constexpr u32 kTypeVolume = 10;
constexpr u32 kTypeCube = 11;
constexpr u32 kTypeLayers = 13;
constexpr u32 kArrangeRows = 8;
constexpr u32 kArrangeTiles = 13;
constexpr u32 kArrangeSpread = 14;
constexpr u64 kLargestTexture = 256ull << 20;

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
        d.layers = d.stored_layers = 6;
    } else if (d.type == kTypeLayers) {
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
};

Layout LayoutOf(u32 data_format, u32 number_format) {
    const bool is_signed = number_format == 1, is_float = number_format == 7, srgb = number_format == 9;
    if (number_format != 0 && !is_signed && !is_float && !srgb) {
        return {}; // integer and scaled formats: not read as floats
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

// The shape of arrangement 14 for an element size (1, 2, 4, 8 or 16 bytes).
struct Spread {
    u32 bank_rows; // tile rows of one bank
    u32 aspect;    // how much wider than tall the macro tile is made
    u32 banks;
    u32 MacroWidth() const { return 8 * 8 * aspect; }
    u32 MacroHeight() const { return 8 * bank_rows * banks / aspect; }
};
Spread SpreadOf(u32 element_bytes) {
    switch (element_bytes) {
    case 1: return {4, 4, 16};
    case 2: return {2, 2, 16};
    case 4:
    case 8: return {1, 1, 16};
    default: return {1, 1, 8};
    }
}

std::vector<Level> LevelsOf(const Description& d, const Layout& layout) {
    if (d.arrangement == kArrangeSpread) { // the first level only
        const Spread spread = SpreadOf(layout.element_bytes);
        std::vector<Level> one(1);
        one[0].width = one[0].columns = d.width;
        one[0].height = one[0].rows = d.height;
        one[0].stored_columns = d.row_length;
        const u32 stored_rows = (d.height + spread.MacroHeight() - 1) / spread.MacroHeight() * spread.MacroHeight();
        one[0].size = static_cast<u64>(d.row_length) * stored_rows * layout.element_bytes;
        return one;
    }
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
        u32 stored_layers =
            d.type == kTypeCube && d.padded && n != 0 ? std::bit_ceil(d.stored_layers) : d.stored_layers;
        if (d.type == kTypeVolume) { // a level's slices lie one after the other, like layers
            stored_layers = d.depth >> n != 0 ? d.depth >> n : 1;
            stored_layers = d.padded ? std::bit_ceil(stored_layers) : stored_layers;
        }
        offset += level.size * stored_layers;
    }
    return levels;
}

bool Readable(u64 address, u64 size) {
    Kernel::Memory::Mapping mapping;
    return Kernel::Memory::Find(address, &mapping) && !mapping.reserved_only &&
           address + size <= mapping.address + mapping.size;
}

// Where element (x, y) of a tile-arranged level sits, in elements from the level's start.
u64 TileIndex(u32 x, u32 y, u32 stored_columns) {
    const u32 tile = (y / 8) * (stored_columns / 8) + x / 8;
    const u32 inside = (x & 1) | ((y & 1) << 1) | ((x & 2) << 1) | ((y & 2) << 2) | ((x & 4) << 2) |
                       ((y & 4) << 3);
    return static_cast<u64>(tile) * 64 + inside;
}

// Where element (x, y) of the first level of an arrangement-14 texture sits, in bytes. `row` is
// the stored row length in elements.
u64 SpreadOffset(u32 x, u32 y, u32 row, u32 size) {
    const Spread spread = SpreadOf(size);
    const u32 tile_bytes = 64 * size;
    const u32 inside = (x & 1) | ((y & 1) << 1) | ((x & 2) << 1) | ((y & 2) << 2) | ((x & 4) << 2) |
                       ((y & 4) << 3);
    const u32 macro_width = spread.MacroWidth(), macro_height = spread.MacroHeight();
    const u64 macro_bytes =
        static_cast<u64>(tile_bytes) * (macro_width / 8) * (macro_height / 8) / (8 * spread.banks);
    const u64 macro = (static_cast<u64>(y / macro_height) * (row / macro_width) + x / macro_width) * macro_bytes;
    const u64 tile = static_cast<u64>((y / 8) % spread.bank_rows) * tile_bytes;
    const u64 plain = macro + tile + static_cast<u64>(inside) * size;
    const u32 tx = x / 8, ty = y / 8;
    const u32 pipe = ((tx ^ ty ^ (tx >> 1)) & 1) | ((((tx >> 1) ^ (ty >> 1)) & 1) << 1) |
                     ((((tx >> 2) ^ (ty >> 2)) & 1) << 2);
    const u32 bx = tx / 8, by = ty / spread.bank_rows;
    u32 bank, bank_bits;
    if (spread.banks == 16) {
        bank = ((bx ^ (by >> 3)) & 1) | ((((bx >> 1) ^ (by >> 2) ^ (by >> 3)) & 1) << 1) |
               ((((bx >> 2) ^ (by >> 1)) & 1) << 2) | ((((bx >> 3) ^ by) & 1) << 3);
        bank_bits = 4;
    } else {
        bank = ((bx ^ (by >> 2)) & 1) | ((((bx >> 1) ^ (by >> 1) ^ (by >> 2)) & 1) << 1) |
               ((((bx >> 2) ^ by) & 1) << 2);
        bank_bits = 3;
    }
    return (plain & 0xFF) | (static_cast<u64>(pipe) << 8) | (static_cast<u64>(bank) << 11) |
           ((plain >> 8) << (11 + bank_bits));
}

// Copies a level into plain row order.
void Straighten(const Description& d, const Layout& layout, const Level& level, u32 layer, u8* out) {
    const u8* in = reinterpret_cast<const u8*>(d.address + level.offset + level.size * layer);
    const u32 size = layout.element_bytes;
    if (d.arrangement == kArrangeSpread) {
        for (u32 y = 0; y < level.rows; ++y) {
            u8* row = out + static_cast<u64>(y) * level.columns * size;
            for (u32 x = 0; x < level.columns; ++x) {
                std::memcpy(row + static_cast<u64>(x) * size, in + SpreadOffset(x, y, level.stored_columns, size),
                            size);
            }
        }
        return;
    }
    if (d.arrangement != kArrangeTiles) {
        for (u32 y = 0; y < level.rows; ++y) {
            std::memcpy(out + static_cast<u64>(y) * level.columns * size,
                        in + static_cast<u64>(y) * level.stored_columns * size,
                        static_cast<u64>(level.columns) * size);
        }
        return;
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

struct LevelPixels {
    u32 width, height;
    std::vector<u8> bytes; // the layers one after the other
};

// A texture on the card from pixels in plain row order. Records into `commands`; the staging
// buffer it returns has to live until those commands have run.
// `depth` other than 0 makes a volume of that many slices (each level has half the one before).
bool CreateImage(const Host::Presenter::Graphics& g, VkCommandBuffer commands, VkFormat format,
                 const std::vector<LevelPixels>& levels, u32 layers, u32 first_level, u32 first_layer,
                 u32 shown_layers, VkComponentMapping mapping, VkImageView* view, VkBuffer* staging,
                 VkDeviceMemory* staging_memory, u32 depth = 0) {
    u64 total = 0;
    for (const LevelPixels& level : levels) {
        total += (level.bytes.size() + 15) & ~15ull;
    }
    VkBufferCreateInfo buffer{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    buffer.size = total;
    buffer.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
    buffer.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    VkMemoryRequirements needs{};
    VkMemoryAllocateInfo allocate{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    void* mapped = nullptr;
    if (Vk::vkCreateBuffer(g.device, &buffer, nullptr, staging) != VK_SUCCESS) {
        return false;
    }
    Vk::vkGetBufferMemoryRequirements(g.device, *staging, &needs);
    allocate.allocationSize = needs.size;
    allocate.memoryTypeIndex = MemoryType(g, needs.memoryTypeBits,
                                          VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                                              VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    if (Vk::vkAllocateMemory(g.device, &allocate, nullptr, staging_memory) != VK_SUCCESS ||
        Vk::vkBindBufferMemory(g.device, *staging, *staging_memory, 0) != VK_SUCCESS ||
        Vk::vkMapMemory(g.device, *staging_memory, 0, VK_WHOLE_SIZE, 0, &mapped) != VK_SUCCESS) {
        return false;
    }
    VkImageCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    info.imageType = depth != 0 ? VK_IMAGE_TYPE_3D : VK_IMAGE_TYPE_2D;
    info.format = format;
    info.extent = VkExtent3D{levels[0].width, levels[0].height, depth != 0 ? depth : 1};
    info.mipLevels = static_cast<u32>(levels.size());
    info.arrayLayers = layers;
    info.samples = VK_SAMPLE_COUNT_1_BIT;
    info.tiling = VK_IMAGE_TILING_OPTIMAL;
    info.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    VkImage image = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    if (Vk::vkCreateImage(g.device, &info, nullptr, &image) != VK_SUCCESS) {
        return false;
    }
    Vk::vkGetImageMemoryRequirements(g.device, image, &needs);
    allocate.allocationSize = needs.size;
    allocate.memoryTypeIndex = MemoryType(g, needs.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (Vk::vkAllocateMemory(g.device, &allocate, nullptr, &memory) != VK_SUCCESS ||
        Vk::vkBindImageMemory(g.device, image, memory, 0) != VK_SUCCESS) {
        return false;
    }
    const VkImageSubresourceRange whole{VK_IMAGE_ASPECT_COLOR_BIT, 0, info.mipLevels, 0, layers};
    VkImageMemoryBarrier barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    barrier.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    barrier.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.image = image;
    barrier.subresourceRange = whole;
    Vk::vkCmdPipelineBarrier(commands, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0,
                             0, nullptr, 0, nullptr, 1, &barrier);
    std::vector<VkBufferImageCopy> regions(levels.size());
    u64 offset = 0;
    for (size_t n = 0; n < levels.size(); ++n) {
        std::memcpy(static_cast<u8*>(mapped) + offset, levels[n].bytes.data(), levels[n].bytes.size());
        regions[n].bufferOffset = offset;
        regions[n].imageSubresource =
            VkImageSubresourceLayers{VK_IMAGE_ASPECT_COLOR_BIT, static_cast<u32>(n), 0, layers};
        const u32 slices = depth >> n != 0 ? depth >> n : 1;
        regions[n].imageExtent = VkExtent3D{levels[n].width, levels[n].height, depth != 0 ? slices : 1};
        offset += (levels[n].bytes.size() + 15) & ~15ull;
    }
    Vk::vkCmdCopyBufferToImage(commands, *staging, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                               static_cast<u32>(regions.size()), regions.data());
    barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    barrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    barrier.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    Vk::vkCmdPipelineBarrier(commands, VK_PIPELINE_STAGE_TRANSFER_BIT,
                             VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 0, nullptr, 0, nullptr, 1, &barrier);
    VkImageViewCreateInfo view_info{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    view_info.image = image;
    view_info.viewType = depth != 0 ? VK_IMAGE_VIEW_TYPE_3D : VK_IMAGE_VIEW_TYPE_2D_ARRAY;
    view_info.format = format;
    view_info.components = mapping;
    view_info.subresourceRange = VkImageSubresourceRange{
        VK_IMAGE_ASPECT_COLOR_BIT, first_level, info.mipLevels - first_level, first_layer, shown_layers};
    return Vk::vkCreateImageView(g.device, &view_info, nullptr, view) == VK_SUCCESS;
}

} // namespace

u8 Kind(const Gcn::TextureWords& texture) {
    const Description d = Describe(texture);
    const bool known_type = d.type == kTypeTwoDimensional || d.type == kTypeOneDimensional ||
                            d.type == kTypeCube || d.type == kTypeLayers || d.type == kTypeVolume;
    const Layout layout = LayoutOf(d.data_format, d.number_format);
    const bool spread = d.arrangement == kArrangeSpread && d.type == kTypeTwoDimensional && !layout.blocks &&
                        layout.element_bytes != 0 && d.row_length >= SpreadOf(layout.element_bytes).MacroWidth() &&
                        d.row_length % SpreadOf(layout.element_bytes).MacroWidth() == 0;
    if (d.address == 0 || !known_type ||
        (d.arrangement != kArrangeRows && d.arrangement != kArrangeTiles && !spread) ||
        d.first_level >= d.levels ||
        d.first_layer + d.layers > d.stored_layers ||
        LayoutOf(d.data_format, d.number_format).element_bytes == 0) {
        return Gcn::kTextureNone;
    }
    return d.type == kTypeOneDimensional ? Gcn::kTexture1D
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

Cache::Key Cache::KeyOf(const Gcn::TextureWords& t) {
    return Key{t.w[0], t.w[1] & 0x3FF0003F, t.w[2] & 0x0FFFFFFF, t.w[3], t.w[4] & 0x07FFFFFF, t.w[5]};
}

bool Cache::Submit() {
    const Host::Presenter::Graphics& g = *setup_.graphics;
    Vk::vkEndCommandBuffer(commands_);
    VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    submit.commandBufferCount = 1;
    submit.pCommandBuffers = &commands_;
    Vk::vkResetFences(g.device, 1, &fence_);
    return Vk::vkQueueSubmit(g.queue, 1, &submit, fence_) == VK_SUCCESS &&
           Vk::vkWaitForFences(g.device, 1, &fence_, VK_TRUE, UINT64_MAX) == VK_SUCCESS;
}

bool Cache::Start(const Setup& setup) {
    setup_ = setup;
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
                    &staging, &staging_memory) &&
        CreateImage(g, commands_, VK_FORMAT_R8G8B8A8_UNORM, white, 1, 0, 0, 1, VkComponentMapping{},
                    &volume_view, &volume_staging, &volume_staging_memory, 1) &&
        CreateImage(g, commands_, VK_FORMAT_R8_UINT, zero, 1, 0, 0, 1, VkComponentMapping{}, &integer_view,
                    &integer_staging, &integer_staging_memory);
    if (!created || !Submit()) {
        LOG_ERROR(kLog, "the stand-in textures could not be made");
        return false;
    }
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

void Cache::ReplaceView(u32 slot, VkImageView view, VkImageLayout layout, bool integer) {
    VkDescriptorImageInfo image{};
    image.imageView = view;
    image.imageLayout = layout;
    VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    write.dstSet = setup_.descriptor_set;
    write.dstBinding = integer ? 2 : 0;
    write.dstArrayElement = slot;
    write.descriptorCount = 1;
    write.descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
    write.pImageInfo = &image;
    Vk::vkUpdateDescriptorSets(setup_.graphics->device, 1, &write, 0, nullptr);
}

u32 Cache::AddView(VkImageView view, VkImageLayout layout, bool integer) {
    u32& next = integer ? next_integer_slot_ : next_slot_;
    if (next >= (integer ? Gcn::kIntegerTextureSlots : Gcn::kTextureSlots)) {
        return 0;
    }
    ReplaceView(next, view, layout, integer);
    return next++;
}

bool Cache::Known(const Gcn::TextureWords& texture) const {
    return slots_.count(KeyOf(texture)) != 0;
}

u32 Cache::Slot(const Gcn::TextureWords& texture) {
    const Key key = KeyOf(texture);
    const auto found = slots_.find(key);
    if (found != slots_.end()) {
        return found->second;
    }
    const Description d = Describe(texture);
    ++kinds_[{d.data_format, d.number_format, d.arrangement, d.type}];
    u32 slot = 0;
    const bool volume = Kind(texture) == Gcn::kTexture3D;
    u32& next = volume ? next_volume_slot_ : next_slot_;
    if (Kind(texture) != Gcn::kTextureNone && next < (volume ? Gcn::kVolumeTextureSlots : Gcn::kTextureSlots)) {
        LARGE_INTEGER frequency, start, end;
        QueryPerformanceFrequency(&frequency);
        QueryPerformanceCounter(&start);
        if (Upload(texture, next)) {
            slot = next++;
            ++uploaded_;
        } else {
            ++refused_;
        }
        QueryPerformanceCounter(&end);
        milliseconds_ += static_cast<double>(end.QuadPart - start.QuadPart) * 1000.0 /
                         static_cast<double>(frequency.QuadPart);
    } else {
        ++refused_;
    }
    slots_[key] = slot;
    return slot;
}

bool Cache::Upload(const Gcn::TextureWords& texture, u32 slot) {
    const Host::Presenter::Graphics& g = *setup_.graphics;
    const Description d = Describe(texture);
    const Layout layout = LayoutOf(d.data_format, d.number_format);
    const std::vector<Level> levels = LevelsOf(d, layout);
    const bool volume = d.type == kTypeVolume;
    const auto slices_of = [&](size_t n) {
        const u32 slices = d.depth >> n != 0 ? d.depth >> n : 1;
        return volume ? slices : d.stored_layers;
    };
    const u64 total = levels.back().offset +
                      levels.back().size * (d.type == kTypeCube && d.padded && levels.size() > 1
                                                ? std::bit_ceil(d.stored_layers)
                                                : slices_of(levels.size() - 1));
    if (total > kLargestTexture || !Readable(d.address, total)) {
        LOG_WARN(kLog, "texture at %#llx (%ux%u, format %u, %u levels): its %llu bytes are not all "
                       "in mapped memory; the stand-in is used",
                 d.address, d.width, d.height, d.data_format, d.levels, total);
        return false;
    }
    std::vector<LevelPixels> pixels(levels.size());
    for (size_t n = 0; n < levels.size(); ++n) {
        const u64 layer_bytes = static_cast<u64>(levels[n].columns) * levels[n].rows * layout.element_bytes;
        pixels[n].width = levels[n].width;
        pixels[n].height = levels[n].height;
        pixels[n].bytes.resize(layer_bytes * slices_of(n));
        for (u32 layer = 0; layer < slices_of(n); ++layer) {
            Straighten(d, layout, levels[n], layer, pixels[n].bytes.data() + layer_bytes * layer);
        }
        bytes_ += pixels[n].bytes.size();
    }
    VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    Vk::vkResetCommandBuffer(commands_, 0);
    Vk::vkBeginCommandBuffer(commands_, &begin);
    const VkComponentMapping mapping{Component(d.select[0]), Component(d.select[1]),
                                     Component(d.select[2]), Component(d.select[3])};
    VkImageView view = VK_NULL_HANDLE;
    VkBuffer staging = VK_NULL_HANDLE;
    VkDeviceMemory staging_memory = VK_NULL_HANDLE;
    const bool created =
        CreateImage(g, commands_, layout.format, pixels, volume ? 1 : d.stored_layers,
                    d.first_level < pixels.size() ? d.first_level : 0,
                    volume ? 0 : d.first_layer, volume ? 1 : d.layers, mapping, &view, &staging,
                    &staging_memory, volume ? d.depth : 0);
    const bool sent = Submit() && created;
    if (staging != VK_NULL_HANDLE) {
        Vk::vkDestroyBuffer(g.device, staging, nullptr);
    }
    if (staging_memory != VK_NULL_HANDLE) {
        Vk::vkFreeMemory(g.device, staging_memory, nullptr);
    }
    if (!sent) {
        LOG_WARN(kLog, "texture at %#llx (%ux%u, format %u): the card did not take it", d.address,
                 d.width, d.height, d.data_format);
        return false;
    }
    VkDescriptorImageInfo image{};
    image.imageView = view;
    image.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    write.dstSet = setup_.descriptor_set;
    write.dstBinding = volume ? 3 : 0;
    write.dstArrayElement = slot;
    write.descriptorCount = 1;
    write.descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
    write.pImageInfo = &image;
    Vk::vkUpdateDescriptorSets(g.device, 1, &write, 0, nullptr);
    LOG_DEBUG(kLog, "texture %u: %#llx, %ux%u, format %u/%u, arrangement %u, %u level(s), %llu bytes",
              slot, d.address, d.width, d.height, d.data_format, d.number_format, d.arrangement,
              d.levels, total);
    return true;
}

bool Cache::KnownSampler(const Gcn::SamplerWords& words, bool compare) const {
    return sampler_slots_.count({words.w[0], words.w[1], words.w[2], words.w[3], compare ? 1u : 0u}) != 0;
}

u32 Cache::SamplerSlot(const Gcn::SamplerWords& words, bool compare) {
    const std::array<u32, 5> key{words.w[0], words.w[1], words.w[2], words.w[3], compare ? 1u : 0u};
    const auto found = sampler_slots_.find(key);
    if (found != sampler_slots_.end()) {
        return found->second;
    }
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
        info.mipLodBias = static_cast<float>(static_cast<s32>(words.w[2] << 18) >> 18) / 256.0f;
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
    LOG_INFO(kLog, "textures: %zu seen, %u sent to the card (%llu MiB, %.0f ms), %u not usable; %zu "
                   "samplers",
             slots_.size(), uploaded_, bytes_ >> 20, milliseconds_, refused_, sampler_slots_.size());
    for (const auto& [kind, count] : kinds_) {
        LOG_INFO(kLog, "  %u texture(s) of data format %u, number format %u, arrangement %u, type %u",
                 count, kind[0], kind[1], kind[2], kind[3]);
    }
}

} // namespace Gpu::Textures
