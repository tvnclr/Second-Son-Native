// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <vector>

#include "base/types.h"

// Block-compressed pictures (BC1 and BC3, the PS4's data formats 35 and 37) turned into plain
// pixels, written from the formats' public description. A block covers 4x4 pixels:
//  - BC1, 8 bytes: two colours in 5:6:5 (little-endian u16 each), then 16 two-bit indices (the
//    pixel at row r, column c at bits 2*(4r+c)). With colour0 > colour1: index 2 = (2*c0+c1)/3,
//    3 = (c0+2*c1)/3; otherwise 2 = (c0+c1)/2 and 3 = transparent black.
//  - BC3, 16 bytes: an alpha block (two 8-bit end values, then 16 three-bit indices in 6 bytes:
//    with a0 > a1 six steps between them, otherwise four and then 0 and 255), then a BC1 colour
//    block always read as four colours.
// Used for the prompt pictures the port paints over (textures.cpp); nothing else needs it.
namespace Gpu::Bc {

// One block into 16 pixels, red, green, blue, alpha, row by row.
void DecodeBc1Block(const u8* block, u8 out[64]);
void DecodeBc3Block(const u8* block, u8 out[64]);

// A whole level, its blocks in row order (`width` and `height` in pixels; a partial block at an
// edge is cut). `bc3` false is BC1. The pixels as red, green, blue, alpha, row by row.
std::vector<u8> DecodeLevel(const u8* blocks, u32 width, u32 height, bool bc3);

} // namespace Gpu::Bc
