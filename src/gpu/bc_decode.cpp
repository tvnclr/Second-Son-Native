// SPDX-License-Identifier: GPL-3.0-or-later
#include "gpu/bc_decode.h"

#include <algorithm>
#include <cstring>

namespace Gpu::Bc {
namespace {

// A 5:6:5 colour widened to 8 bits a channel (the top bits repeated below).
void Expand565(u16 c, u8 rgb[3]) {
    const u32 r = (c >> 11) & 31, g = (c >> 5) & 63, b = c & 31;
    rgb[0] = static_cast<u8>((r << 3) | (r >> 2));
    rgb[1] = static_cast<u8>((g << 2) | (g >> 4));
    rgb[2] = static_cast<u8>((b << 3) | (b >> 2));
}

// The colour half of a block; `four` forces the four-colour mode (BC3's colour block).
void Colours(const u8* block, bool four, u8 out[64]) {
    const u16 c0 = static_cast<u16>(block[0] | (block[1] << 8)), c1 = static_cast<u16>(block[2] | (block[3] << 8));
    u8 palette[4][4] = {};
    Expand565(c0, palette[0]);
    Expand565(c1, palette[1]);
    palette[0][3] = palette[1][3] = 255;
    if (four || c0 > c1) {
        for (u32 i = 0; i < 3; ++i) {
            palette[2][i] = static_cast<u8>((2 * palette[0][i] + palette[1][i]) / 3);
            palette[3][i] = static_cast<u8>((palette[0][i] + 2 * palette[1][i]) / 3);
        }
        palette[2][3] = palette[3][3] = 255;
    } else {
        for (u32 i = 0; i < 3; ++i) {
            palette[2][i] = static_cast<u8>((palette[0][i] + palette[1][i]) / 2);
        }
        palette[2][3] = 255; // palette[3] stays transparent black
    }
    const u32 indices = static_cast<u32>(block[4]) | (static_cast<u32>(block[5]) << 8) |
                        (static_cast<u32>(block[6]) << 16) | (static_cast<u32>(block[7]) << 24);
    for (u32 p = 0; p < 16; ++p) {
        std::memcpy(out + 4 * p, palette[(indices >> (2 * p)) & 3], 4);
    }
}

} // namespace

void DecodeBc1Block(const u8* block, u8 out[64]) {
    Colours(block, false, out);
}

void DecodeBc3Block(const u8* block, u8 out[64]) {
    Colours(block + 8, true, out);
    const u32 a0 = block[0], a1 = block[1];
    u8 alpha[8] = {static_cast<u8>(a0), static_cast<u8>(a1)};
    if (a0 > a1) {
        for (u32 i = 1; i < 7; ++i) {
            alpha[i + 1] = static_cast<u8>(((7 - i) * a0 + i * a1) / 7);
        }
    } else {
        for (u32 i = 1; i < 5; ++i) {
            alpha[i + 1] = static_cast<u8>(((5 - i) * a0 + i * a1) / 5);
        }
        alpha[6] = 0;
        alpha[7] = 255;
    }
    u64 indices = 0;
    for (u32 i = 0; i < 6; ++i) {
        indices |= static_cast<u64>(block[2 + i]) << (8 * i);
    }
    for (u32 p = 0; p < 16; ++p) {
        out[4 * p + 3] = alpha[(indices >> (3 * p)) & 7];
    }
}

std::vector<u8> DecodeLevel(const u8* blocks, u32 width, u32 height, bool bc3) {
    std::vector<u8> pixels(4ull * width * height);
    const u32 across = (width + 3) / 4, down = (height + 3) / 4, size = bc3 ? 16 : 8;
    u8 block[64];
    for (u32 by = 0; by < down; ++by) {
        for (u32 bx = 0; bx < across; ++bx) {
            const u8* in = blocks + (static_cast<u64>(by) * across + bx) * size;
            bc3 ? DecodeBc3Block(in, block) : DecodeBc1Block(in, block);
            for (u32 r = 0; r < 4 && by * 4 + r < height; ++r) {
                const u32 columns = std::min<u32>(4, width - bx * 4);
                std::memcpy(pixels.data() + 4 * (static_cast<u64>(by * 4 + r) * width + bx * 4), block + 16 * r,
                            4ull * columns);
            }
        }
    }
    return pixels;
}

} // namespace Gpu::Bc
