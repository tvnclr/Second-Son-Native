// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <vector>

#include "base/types.h"

// The hand scanner's prompt for the keyboard and mouse or an Xbox-style controller
// (prompt_pictures, textures.cpp): the game's touch pad plate (the HUD's, core_common 1606, and the
// scene's swipe hint, core_seaport 1065, in the 1.07 packs) with the port's sprayed pair painted on
// it, as approved by the owner on 26/11/2026 (local\handoff\work\secundario\stage3-sheet-white.png):
// a white block (the finger key T, or View) and a bare symbol with its arrow (the mouse, or the
// right stick). Pure processor work on decoded pixels,
// so a test can run it on the game's own plate without the card.
namespace Gpu::Prompts {

struct Image {
    u32 width = 0, height = 0;
    std::vector<u8> rgba; // red, green, blue, alpha (not premultiplied), rows from the top
};

// `plate` is the plate's first level, size x size, red green blue alpha, rows as the game keeps
// them (upside down). Paints over the plate's touch pad dots that the symbols would touch (with
// the dark around them), then the key block and the mouse at the approved layout: the pair
// centred on the plate's box by what is painted. Returns how many dots were painted over. `key` is
// the block (key_T or xbox_view), `mouse` the bare symbol (mouse or stick).
// `mask`, when given, gets the symbols' coverage (0..255 a pixel, the plate's row order): the game
// draws the plate dimmed, and the symbols are sent brighter than white there (textures.cpp).
// `two_blocks`: `mouse` is a second key block, laid as large as the first (both halves of the pad).
u32 ComposeScannerPlate(std::vector<u8>& plate, u32 size, const Image& key, const Image& mouse,
                        std::vector<u8>* mask = nullptr, bool two_blocks = false);

// The game's coloured prompt pictures (stage 6, 26/11/2026): a symbol on a sprayed shape whose
// colour belongs to the game (the owner: red stays red, blue stays blue, orange stays orange).
// How the game's own symbol stands out from its shape:
enum class SymbolKind : u8 {
    kLight,     // lighter than the shape and nearly grey: the white stencil "R2" / "L2" on a block
    kSaturated, // strongly coloured on a dark shape: the blue triangle, the red square in a circle
};
// Paints the game's symbol out of `picture` (width x height, red green blue alpha, rows as the
// game keeps them: upside down), each of its pixels taking the mean of the shape around it, and
// lays `glyph` (white on transparent, rows from the top) where it was: as high as the old symbol
// (narrower if it would grow much wider), centred on it, in the old symbol's own mean colour. The
// picture goes through the game's own dimming as before, so the new symbol shows as the old one
// did. False, and `picture` unchanged, when no symbol is found.
// A circle's symbol (kSaturated) goes to the middle of the dark circle, is given a sprayed look and
// is turned by `tilt_degrees` (clockwise), as the game's own square is drawn a little crooked.
bool RepaintSymbol(std::vector<u8>& picture, u32 width, u32 height, SymbolKind kind, const Image& glyph,
                   double tilt_degrees = 0);

// The spray can's motion prompts (owner, 28/11/2026: "faz a plaquinha"): the game's drawing stays,
// and `badge` (a sprayed key block, rows from the top) is laid over it, `size` pixels a side, its
// top left corner at (left, top) counted from the top of the picture as it is shown. `picture` is
// width x height, red green blue alpha, rows as the game keeps them (upside down). The badge is
// scaled by the mean of the pixels it covers and laid on by its alpha.
void PaintBadge(std::vector<u8>& picture, u32 width, u32 height, const Image& badge, u32 left, u32 top, u32 size);

// A key's symbol painted on one arm of the game's d-pad drawing (the direction choices of the
// stencil art and of the karma moments): the arm stays as the game painted it and gets `glyph`
// (white on transparent) in a sprayed look, within size x size about the given middle, dark on a
// grey arm and white on a coloured one. `picture`: rows as the game keeps them (upside down).
// `arrow` 0..3 (up, right, down, left) draws an arrow instead of `glyph` (an arrow key).
void PaintArmSymbol(std::vector<u8>& picture, u32 width, u32 height, const Image& glyph, u32 centre_x, u32 centre_y,
                    u32 size, int arrow = -1);

} // namespace Gpu::Prompts
