// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <map>
#include <vector>

#include "base/types.h"
#include "host/vk.h"

namespace Gpu {

// The frames-a-second number drawn in the top right corner of the game's picture in the window
// (setting show_fps): a small pill in the launcher's colours with the number and "FPS" in its
// display font (Bahnschrift), drawn by one small program of the port's own after the game's
// finished picture is in the window's image. Nothing of it is in the pictures the tools read back.
// The letters are drawn once for each size the window asks for (Windows' own text drawing, into a
// one-byte-a-pixel picture on the card). Objects are created on first use and have the renderer's
// lifetime.
class FpsCounter {
public:
    FpsCounter() = default;
    ~FpsCounter();
    FpsCounter(const FpsCounter&) = delete;
    FpsCounter& operator=(const FpsCounter&) = delete;
    // Draws `number` (0 to 9999) into `to`, an image of `format` and `extent` in the
    // colour-attachment layout. Does nothing when the objects cannot be made (logged once). `row`:
    // 0 in the corner, 1 just under it (frame generation: the pictures shown, then the game's own).
    void Draw(VkDevice device, VkCommandBuffer commands, VkImageView to, VkFormat format, VkExtent2D extent,
              u32 number, u32 row = 0);
    // Frame generation: one pill "<game> FPS | <shown> FG" (the owner's choice of 05/12/2026): the
    // game's own frames a second, a thin line, then the pictures shown with the generated ones.
    void DrawPair(VkDevice device, VkCommandBuffer commands, VkImageView to, VkFormat format, VkExtent2D extent,
                  u32 game, u32 shown);

private:
    // The glyphs at one size: the ten digits in cells of one width, then "FPS", in one row.
    struct Glyphs {
        u32 width = 0, height = 0; // of the row, in pixels
        u32 cell = 0;              // a digit's cell
        u32 label_x = 0, label_width = 0;
        u32 fg_x = 0, fg_width = 0; // "FG"
        VkImage image = VK_NULL_HANDLE;
        VkDeviceMemory memory = VK_NULL_HANDLE;
        VkImageView view = VK_NULL_HANDLE;
        VkBuffer staging = VK_NULL_HANDLE; // kept: the copy from it runs with the frame
        VkDeviceMemory staging_memory = VK_NULL_HANDLE;
        VkDescriptorSet set = VK_NULL_HANDLE;
    };
    bool Init(VkDevice device);
    VkPipeline Pipeline(VkDevice device, VkFormat format);
    const Glyphs* GlyphsFor(VkDevice device, VkCommandBuffer commands, u32 size);
    bool failed_ = false;
    VkDevice device_ = VK_NULL_HANDLE;
    VkDescriptorSetLayout set_layout_ = VK_NULL_HANDLE;
    VkDescriptorPool pool_ = VK_NULL_HANDLE;
    VkSampler sampler_ = VK_NULL_HANDLE;
    VkPipelineLayout layout_ = VK_NULL_HANDLE;
    std::map<VkFormat, VkPipeline> pipelines_;
    std::map<u32, Glyphs> glyphs_; // by the font's size in pixels
};

} // namespace Gpu
