// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "base/types.h"

// The game's frame drawn by the graphics card (src/gpu/renderer.cpp), setting gpu_view=1.
//
// It follows the game's command stream and repeats every draw with Vulkan: the game's vertex and
// pixel programs translated to SPIR-V (gpu/gcn_spirv.h), into pictures of our own that stand for
// the ones the game draws into, with the state the registers ask for (depth and stencil tests,
// blending, culling, scissor, depth offset). The card reads vertices, indices and constants
// straight from the game's memory, which it is handed as one buffer, as on the PS4, where both
// processors share it. Textures come from gpu/textures.h; a picture one pass drew is the texture
// of a later pass.
//
// Compute programs run too, where the graphics stream or one of the compute queues dispatches
// them: they read and write the game's memory through the same buffer, and write textures.
//
// What it does not do yet: geometry and tessellation stages, the rarer primitive kinds, pixel
// programs that write textures, and writing the pictures back to the game's memory.
namespace Gpu::Renderer {

bool Enabled();
// One packet of the graphics command stream, in submission order.
void OnPacket(u32 header, const u32* body, u32 body_words);
// One packet of a compute queue's stream (queues are numbered as the game's submits name them).
void OnComputePacket(u32 queue, u32 header, const u32* body, u32 body_words);
// The end of one submission: what was recorded is sent to the card and waited for, so the card
// has read the game's memory before the game goes on and may change it.
void OnSubmitEnd();
// The GPU's global store as the card holds it (Gcn::kGlobalStoreWords words), for the packets
// that fill it or copy from it; null when the card is not drawing. Call OnSubmitEnd first.
u8* GlobalStore();
// A frame ends: the picture goes to the window.
void OnFlip();

} // namespace Gpu::Renderer
