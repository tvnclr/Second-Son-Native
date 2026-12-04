// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <cstddef>

#include "base/types.h"

namespace DebugMoment {

struct ClothPenetration {
    u32 count = 0;
    u32 pinned = 0;
    double depth_sum = 0;
    double depth_max = 0;
    double movable_depth_max = 0;
};

bool IsCapturingClothMotion() noexcept;
// Records the skinned targets and positions handed to the garment's output stage.
void CaptureClothMotion(u32 solves, float step, bool fixed, const void* targets, const void* positions,
                        u32 iteration, u32 warmup_count, s32 volumes,
                        const ClothPenetration& before, const ClothPenetration& after) noexcept;

bool IsSupportedImage(const u8* file, size_t bytes);
void Install(bool supported);
bool Request();
// How many reports were asked for so far (F8): the renderer adds its own part to each.
u32 Marks();
void RendererFrame(u64 frame, size_t pipelines_pending, size_t textures_pending);
u64 TextureOwner(u64 address, u32 width, u32 height);
// The resource id of the menu the game has in front (the 1.07 executable: the pointer at
// 0x801D1F800, its data at +0x28, the id at +0x18), or 0: no menu, or it could not be read. Any
// thread. Ids of the interface sheet: the OPTIONS page is kMenuOptions or kMenuOptionsAlternate.
u64 ForegroundMenuId();
inline constexpr u64 kMenuOptions = 0x98AB50B6F86CB2E9ull, kMenuOptionsAlternate = 0xAFD29C6E627DF6F4ull;
inline constexpr u64 kMenuPausePanel = 0x0DB7E58F9DC7B9E7ull;

} // namespace DebugMoment
