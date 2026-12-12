// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <array>

#include "host/vk.h"

namespace Gpu {

// dlss_trail_meter: the words of one slot's counters (half for pixels whose history is brighter than
// anything around them now, half for darker), and the bytes between two slots in the buffer.
constexpr u32 kTrailCounters = 128;
constexpr u32 kTrailSlotBytes = 512;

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
    // `rounds`: the pass also keeps the rounds' brightest squares (dlss_steady_ceiling on).
    // `meter`: the pass counts trails into a storage buffer (binding 6; dlss_trail_meter).
    // `counts`: the lit frames of this round and the last (dlss_steady_lit_frames; only with `rounds`).
    bool Ready(VkDevice device, bool rounds = false, bool meter = false, bool counts = false);
    // One of eight slots (four frames of two chains): the caller uses a slot again only when the
    // commands that used it have run.
    // The four pictures read: the lit scene now, the mean before, the motion values, the scene's depth
    // (a depth view, reversed: the sky at 0); each with its layout.
    // The fifth: DLSS's effect mask (one channel, the scene's size; any picture when `effects` is off).
    // The sixth: the rounds' brightest squares of the frame before (dlss_steady_ceiling; steady_ceiling.h).
    // `counters`: dlss_trail_meter's buffer, `offset` this slot's kTrailSlotBytes in it (with the meter on).
    void SetSources(u32 slot, const VkImageView views[6], const VkImageLayout layouts[6], VkBuffer counters = VK_NULL_HANDLE,
                    VkDeviceSize offset = 0, VkImageView lit_frames = VK_NULL_HANDLE,
                    VkImageLayout lit_frames_layout = VK_IMAGE_LAYOUT_UNDEFINED);
    // Draws the mean of capped squares into `mean` and its square root into `root`. When there is
    // no history or the weight reaches 1, `root` uses the current nonnegative pixel directly.
    // `sky_fresh`: where the depth is the sky's, the weight is 1 (dlss_steady_sky).
    // `ghosts`: a light that passed once is not kept (dlss_steady_ghosts).
    // `effects`: under the effect mask (at least `effect_level`) the history is held to this frame's
    // neighbours (dlss_steady_focus_effects). `rounds` gets this frame's rounds' brightest squares;
    // `ceiling` holds the history under them (dlss_steady_ceiling), `round_start` at a jitter round's
    // first frame.
    void Draw(VkCommandBuffer commands, u32 slot, VkImageView mean, VkImageView root, VkImageView rounds, VkImageView lit_frames,
              VkExtent2D extent,
              float weight, float scale_x, float scale_y, bool sky_fresh, bool ghosts, bool effects, float effect_level,
              bool ceiling, bool round_start, bool meter = false, bool depth_tag = false, bool view = false,
              float lit_share = 0.0f, u32 places = 0, bool taps_near = false, u32 phase = 0, bool phases = false) const;
    // (`meter`: count trails, dlss_trail_meter; `depth_tag`: the mean's alpha carries its depth and a history
    // of another depth is held to this frame's neighbours, dlss_steady_depth; `view`: the root shows the
    // trail image instead, dlss_trail_view.)

private:
    bool tried_ = false;
    bool rounds_ = false;
    bool meter_ = false;
    bool counts_ = false;
    VkDevice device_ = VK_NULL_HANDLE;
    VkSampler sampler_ = VK_NULL_HANDLE;
    VkDescriptorPool pool_ = VK_NULL_HANDLE;
    VkDescriptorSetLayout set_layout_ = VK_NULL_HANDLE;
    VkPipelineLayout layout_ = VK_NULL_HANDLE;
    VkPipeline pipeline_ = VK_NULL_HANDLE;
    std::array<VkDescriptorSet, 8> sets_{};
};

} // namespace Gpu
