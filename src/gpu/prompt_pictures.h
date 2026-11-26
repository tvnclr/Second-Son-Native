// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <vector>

#include "base/types.h"

// The hand scanner's prompt for the keyboard and mouse (prompt_pictures, textures.cpp): the
// game's HUD touch pad plate (core_common 1605/1606 in the 1.07 packs) with the port's sprayed key
// block and mouse painted on it, as approved by the owner on 26/11/2026
// (local\handoff\work\secundario\stage3-sheet-white.png). Pure processor work on decoded pixels,
// so a test can run it on the game's own plate without the card.
namespace Gpu::Prompts {

struct Image {
    u32 width = 0, height = 0;
    std::vector<u8> rgba; // red, green, blue, alpha (not premultiplied), rows from the top
};

// `plate` is the plate's first level, size x size, red green blue alpha, rows as the game keeps
// them (upside down). Paints over the plate's touch pad dots that the symbols would touch (with
// the dark around them), then the key block and the mouse at the approved layout: the pair
// centred on the plate's box by what is painted. Returns how many dots were painted over.
u32 ComposeScannerPlate(std::vector<u8>& plate, u32 size, const Image& key, const Image& mouse);

} // namespace Gpu::Prompts
