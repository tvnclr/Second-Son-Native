// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "base/types.h"

// The first drawing done by the graphics card (src/gpu/renderer.cpp), setting gpu_view=1.
//
// It follows the game's command stream and, for the draws of the scene's main geometry passes,
// runs the game's own vertex programs on the graphics card, translated to SPIR-V
// (gpu/gcn_spirv.h). The card reads vertices, indices and constants straight from the game's
// memory, which it is handed as one buffer, as on the PS4, where both processors share it.
//
// What it is not yet: the game's pixel programs, textures, render targets and passes. Every
// triangle of the scene goes to one picture of our own, shaded by a small stand-in pixel program
// (how much the surface faces the viewer, with distance haze), the same look as the CPU picture
// of gpu/geometry_view.h, but drawn on every frame.
namespace Gpu::Renderer {

bool Enabled();
// One packet of the graphics command stream, in submission order.
void OnPacket(u32 header, const u32* body, u32 body_words);
// The end of one submission: what was recorded is sent to the card and waited for, so the card
// has read the game's memory before the game goes on and may change it.
void OnSubmitEnd();
// A frame ends: the picture goes to the window.
void OnFlip();

} // namespace Gpu::Renderer
