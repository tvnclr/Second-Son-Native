// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <array>

#include "host/vk.h"

namespace Gpu {

// With DLSS the small scene is shifted by part of a pixel every frame, so a light smaller than a
// pixel is drawn in some frames and not in others. The game's bloom is made from one frame, and
// the light's whole glow then went on and off (docs/dlss.md, "far lights blink"). This pass keeps a
// running mean for the bloom to read: each frame, the mean of the frame before, looked up where
// each pixel was then (the game's motion values), moves a part of the way to the new frame.
// The mean is of the squares, and the bloom reads its root. A plain mean keeps the light's energy
// as it truly is, a small part of a pixel, and the glow all but goes (tried on 26/11/2026); at the
// game's own size the same light fills a whole pixel in every frame, and that glow is the game's
// look. With the root of the mean square, a light drawn in one frame of ten keeps about a third of
// its brightness (0.1 to the power of a half), which over the larger pixel of the small scene is
// what one full pixel has at the game's size; anything steady from frame to frame stays as it is.
// Only what stands still on the screen is averaged. Where the picture moves (the motion values:
// two pixels a frame or more), the bloom reads the frame as it is: a root of a mean square is
// larger than the mean of anything that changes, and with the camera turning the whole picture
// gained 5 to 8 levels of glow (measured on 26/11/2026); and a light that moves is not seen to
// blink.
// Objects are created on first use and have the renderer's lifetime.
class SteadyBlend {
public:
    SteadyBlend() = default;
    ~SteadyBlend();
    SteadyBlend(const SteadyBlend&) = delete;
    SteadyBlend& operator=(const SteadyBlend&) = delete;
    // False when the objects could not be made (logged once).
    bool Ready(VkDevice device);
    // One of eight slots (four frames of two chains): the caller uses a slot again only when the
    // commands that used it have run.
    // The four pictures read: the lit scene now, the mean before, the motion values, the scene's depth
    // (a depth view, reversed: the sky at 0); each with its layout.
    // The fifth: DLSS's effect mask (one channel, the scene's size; any picture when `effects` is off).
    void SetSources(u32 slot, const VkImageView views[5], const VkImageLayout layouts[5]);
    // Draws the mean of capped squares into `mean` and its square root into `root`. When there is
    // no history or the weight reaches 1, `root` uses the current nonnegative pixel directly.
    // `sky_fresh`: where the depth is the sky's, the weight is 1 (dlss_steady_sky).
    // `ghosts`: a light that passed once is not kept (dlss_steady_ghosts).
    // `effects`: where the effect mask is at least `effect_level`, the weight is 1 (dlss_steady_focus_effects).
    void Draw(VkCommandBuffer commands, u32 slot, VkImageView mean, VkImageView root, VkExtent2D extent, float weight,
              float scale_x, float scale_y, bool sky_fresh, bool ghosts, bool effects = false, float effect_level = 1.0f) const;

private:
    bool tried_ = false;
    VkDevice device_ = VK_NULL_HANDLE;
    VkSampler sampler_ = VK_NULL_HANDLE;
    VkDescriptorPool pool_ = VK_NULL_HANDLE;
    VkDescriptorSetLayout set_layout_ = VK_NULL_HANDLE;
    VkPipelineLayout layout_ = VK_NULL_HANDLE;
    VkPipeline pipeline_ = VK_NULL_HANDLE;
    std::array<VkDescriptorSet, 8> sets_{};
};

} // namespace Gpu
