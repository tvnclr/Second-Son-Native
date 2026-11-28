// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <array>
#include <map>

#include "host/vk.h"

namespace Gpu {

// The game's left/darker end requests gamma > 1. Confirm the exponent on a PS4 capture.
inline constexpr bool kUseReciprocalGamma = false;

// The largest rectangle of `source`'s shape in the middle of `target` (the window's picture keeps
// its 16:9 whatever the window's shape, with black bars). A difference of a pixel is not a bar.
VkRect2D FitRect(VkExtent2D source, VkExtent2D target);

// The window's image of this frame (Host::Presenter::AcquireTarget says it). A copy into it keeps
// the picture's shape (FitRect, black around); a copy into any other image fills it, as before
// 28/11/2026 (the pictures the tools read back, the raw render-target dumps).
void MarkWindowImage(VkImage image, VkImageView view);

// The normal final copy and the copy used for raw render-target dumps.
void Blit(VkCommandBuffer commands, VkImage from, VkExtent2D from_size, VkImage to, VkExtent2D to_size);

// Final SDR brightness and sharpening. Objects are created on first use and have renderer/device lifetime.
class GammaBlit {
public:
    GammaBlit() = default;
    ~GammaBlit();
    GammaBlit(const GammaBlit&) = delete;
    GammaBlit& operator=(const GammaBlit&) = delete;
    VkPipeline Pipeline(VkDevice device, VkFormat format);
    // The caller owns the two slots and may update one only after its previous commands finish.
    void SetSource(VkDevice device, u32 slot, VkImageView view, VkImageLayout layout);
    // `sharpness`: how far each pixel is pushed away from the mean of its neighbours (0: not at
    // all); `source`: the size of the picture read.
    void Draw(VkCommandBuffer commands, VkPipeline pipeline, u32 slot, VkImageView to,
              VkExtent2D extent, float gamma, float sharpness, VkExtent2D source) const;

private:
    bool Init(VkDevice device);
    VkDevice device_ = VK_NULL_HANDLE;
    VkSampler sampler_ = VK_NULL_HANDLE;
    VkDescriptorPool pool_ = VK_NULL_HANDLE;
    VkDescriptorSetLayout set_layout_ = VK_NULL_HANDLE;
    VkPipelineLayout layout_ = VK_NULL_HANDLE;
    std::array<VkDescriptorSet, 2> sets_{};
    std::map<VkFormat, VkPipeline> pipelines_;
};

} // namespace Gpu
