// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <array>
#include <map>
#include <vector>

#include "base/types.h"
#include "gpu/gcn_spirv.h"
#include "host/presenter.h"

// The game's textures and samplers on the graphics card (src/gpu/textures.cpp).
//
// A texture is known by its descriptor, eight words the pixel program loads: where the pixels
// are in the game's memory, size, format, how many detail levels, and the way the PS4 arranges
// the pixels in memory. The first time a descriptor is seen its pixels are read from the game's
// memory, put in plain row order and sent to the card; from then on the descriptor stands for a
// slot in the texture array the translated programs index (gcn_spirv.h).
//
// On the card every texture is a stack of layers (gcn_spirv.h): one layer for a plain picture,
// six for a cube map. The pictures the game draws into are textures too, but those live in the
// renderer; it hands their views to AddView and gets a slot back.
//
// Not covered yet: textures the game changes after their first use (they keep the first
// contents), and the kinds Kind() turns down (volumes, integer formats and the "2D tiled"
// arrangement), which read as zero.
namespace Gpu::Textures {

struct Setup {
    const Host::Presenter::Graphics* graphics = nullptr;
    VkCommandPool pool = VK_NULL_HANDLE;
    // binding 0: textures, binding 1: samplers, binding 2: integer textures, binding 3: volumes
    VkDescriptorSet descriptor_set = VK_NULL_HANDLE;
};

// What a texture is to a translated program: Gcn::kTextureNone when this module cannot put it
// on the card, else one of the other kinds of gcn_spirv.h.
u8 Kind(const Gcn::TextureWords& texture);

// The parts of a descriptor the renderer needs to recognise one of its own pictures.
struct Shape {
    u64 address;
    u32 width, height;
    u32 type;         // 9 two-dimensional, 11 cube, 13 layers
    u32 data_format, number_format;
    u32 first_layer, layers;
    u32 first_level, levels; // the level a read starts at, and how many the texture has
    VkFormat format;         // undefined when the card has none for it
    u32 select[4]; // what x, y, z, w receive: 0 zero, 1 one, 4..7 the first..fourth component
};
Shape ShapeOf(const Gcn::TextureWords& texture);

class Cache {
public:
    // Fills every slot with a stand-in (a white pixel, a plain sampler). Uses the queue.
    bool Start(const Setup& setup);
    // Whether Slot() would have to send the texture to the card (which uses the queue).
    bool Known(const Gcn::TextureWords& texture) const;
    // The texture's slot; 0, the stand-in, when it cannot be read.
    u32 Slot(const Gcn::TextureWords& texture);
    // Whether SamplerSlot would have to change the descriptor set.
    bool KnownSampler(const Gcn::SamplerWords& sampler, bool compare) const;
    // `compare`: for reads that compare with a reference value (shadow maps).
    u32 SamplerSlot(const Gcn::SamplerWords& sampler, bool compare);
    // A slot for a view made elsewhere (a picture the game draws into), or 0 when none is left.
    // `integer`: the view gives whole numbers and the slot is one of the integer array.
    // Changes the descriptor set: nothing recorded with it may be waiting.
    u32 AddView(VkImageView view, VkImageLayout layout, bool integer);
    // Puts another view into a slot AddView gave out.
    void ReplaceView(u32 slot, VkImageView view, VkImageLayout layout, bool integer);
    void LogReport() const;

private:
    using Key = std::array<u32, 6>;
    static Key KeyOf(const Gcn::TextureWords& texture);
    bool Upload(const Gcn::TextureWords& texture, u32 slot);
    bool Submit();

    Setup setup_;
    VkCommandBuffer commands_ = VK_NULL_HANDLE;
    VkFence fence_ = VK_NULL_HANDLE;
    std::map<Key, u32> slots_;
    std::map<std::array<u32, 5>, u32> sampler_slots_;
    u32 next_slot_ = 1;
    u32 next_sampler_slot_ = 1;
    u32 next_integer_slot_ = 1;
    u32 next_volume_slot_ = 1;
    // For the end-of-run report: textures by format and arrangement.
    std::map<std::array<u32, 4>, u32> kinds_;
    u64 bytes_ = 0;
    u32 uploaded_ = 0, refused_ = 0;
    double milliseconds_ = 0;
};

} // namespace Gpu::Textures
