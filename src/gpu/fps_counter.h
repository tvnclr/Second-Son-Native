// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <map>

#include "base/types.h"
#include "host/vk.h"

namespace Gpu {

// The frames-a-second number drawn in the top right corner of the window's picture (setting
// show_fps): up to four white digits on a dark plate, drawn by one small program of the port's
// own after the game's finished picture is in the window's image. Nothing of it is in the pictures
// the tools read back. Objects are created on first use and have the renderer's lifetime.
class FpsCounter {
public:
    FpsCounter() = default;
    ~FpsCounter();
    FpsCounter(const FpsCounter&) = delete;
    FpsCounter& operator=(const FpsCounter&) = delete;
    // Draws `number` (0 to 9999) into `to`, an image of `format` and `extent` in the
    // colour-attachment layout. Does nothing when the objects cannot be made (logged once).
    void Draw(VkDevice device, VkCommandBuffer commands, VkImageView to, VkFormat format, VkExtent2D extent,
              u32 number);

private:
    VkPipeline Pipeline(VkDevice device, VkFormat format);
    bool failed_ = false;
    VkDevice device_ = VK_NULL_HANDLE;
    VkPipelineLayout layout_ = VK_NULL_HANDLE;
    std::map<VkFormat, VkPipeline> pipelines_;
};

} // namespace Gpu
