// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <array>

#include "host/vk.h"

namespace Gpu {

// DLSS's bias-current-colour mask for the game's effects (fire, embers, sparks, smoke). Those
// draws write no motion of their own, so DLSS reads the ground's motion under them and keeps their
// old places in its history: an ember flying over the trees left a red streak (the owner,
// 07/12/2026: "ainda tem rastro"). The mask tells DLSS to trust this frame's colour where an effect
// drew. It is made from what the effects added to the lit scene: the scene is copied when a run of
// see-through draws begins, and when the run ends this pass writes, into the mask (blended by
// MAX), how much of each pixel's brightness the run added, as a part of the whole: 0 below `low`,
// 1 from `high` on. Objects are created on first use and have the renderer's lifetime.
class EffectMask {
public:
    EffectMask() = default;
    ~EffectMask();
    EffectMask(const EffectMask&) = delete;
    EffectMask& operator=(const EffectMask&) = delete;
    // False when the objects could not be made (logged once).
    bool Ready(VkDevice device);
    // One of four slots (the commands of four frames ago have run): the scene before the run and
    // the scene now, each with its layout. Set once a frame: both pictures stay the same in a frame.
    void SetSources(u32 slot, VkImageView before, VkImageLayout before_layout, VkImageView now, VkImageLayout now_layout);
    // Adds a run's part into `mask` (one channel, cleared at the frame's first run by the caller).
    void Draw(VkCommandBuffer commands, u32 slot, VkImageView mask, VkExtent2D extent, float low, float high) const;
    // Multiplies the whole mask by `keep` (0..1): the places effects left in the frames before fade
    // out over a few frames instead of at once. DLSS's trail lies where the ember WAS, where the
    // new frame has nothing to mark.
    void Fade(VkCommandBuffer commands, VkImageView mask, VkExtent2D extent, float keep) const;
    // What DLSS reads: 1 where `mask` (with its faded places) is at least `threshold`, else 0. A
    // mask in between made DLSS draw longer arcs behind the embers than none (07/12/2026); a whole
    // 1 made them short sparks.
    void Resolve(VkCommandBuffer commands, u32 slot, VkImageView mask, VkImageLayout mask_layout, VkImageView out,
                 VkExtent2D extent, float threshold);

private:
    bool tried_ = false;
    VkDevice device_ = VK_NULL_HANDLE;
    VkSampler sampler_ = VK_NULL_HANDLE;
    VkDescriptorPool pool_ = VK_NULL_HANDLE;
    VkDescriptorSetLayout set_layout_ = VK_NULL_HANDLE;
    VkPipelineLayout layout_ = VK_NULL_HANDLE;
    VkPipeline pipeline_ = VK_NULL_HANDLE;
    VkPipeline fade_ = VK_NULL_HANDLE;
    VkPipeline resolve_ = VK_NULL_HANDLE;
    std::array<VkDescriptorSet, 4> sets_{};
    std::array<VkDescriptorSet, 4> resolve_sets_{};
};

} // namespace Gpu
