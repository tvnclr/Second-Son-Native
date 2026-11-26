// SPDX-License-Identifier: GPL-3.0-or-later
// The BC1/BC3 decoder (gpu/bc_decode.cpp) against blocks whose pixels were worked out by hand.
//   .\tools\check.ps1 -Exe out\t\bc_decode_test.exe src\tests\bc_decode_test.cpp src\gpu\bc_decode.cpp
#include <cstdio>
#include <cstring>

#include "gpu/bc_decode.h"

namespace {

int failures = 0;

void Expect(const char* what, const u8* pixel, u8 r, u8 g, u8 b, u8 a) {
    if (pixel[0] != r || pixel[1] != g || pixel[2] != b || pixel[3] != a) {
        ++failures;
        std::printf("FAIL: %s: got %u %u %u %u, want %u %u %u %u\n", what, pixel[0], pixel[1], pixel[2], pixel[3], r,
                    g, b, a);
    }
}

} // namespace

int main() {
    u8 out[64];

    // BC1, four colours: c0 = 0xF800 (pure red: 31 -> 255), c1 = 0x001F (pure blue). Index bytes
    // 0xE4 = 0b11'10'01'00: pixel 0 index 0, pixel 1 index 1, pixel 2 index 2, pixel 3 index 3.
    // Index 2 = (2*c0 + c1)/3 = (170, 0, 85); index 3 = (c0 + 2*c1)/3 = (85, 0, 170).
    const u8 four[8] = {0x00, 0xF8, 0x1F, 0x00, 0xE4, 0xE4, 0xE4, 0xE4};
    Gpu::Bc::DecodeBc1Block(four, out);
    Expect("bc1 four, index 0", out + 0, 255, 0, 0, 255);
    Expect("bc1 four, index 1", out + 4, 0, 0, 255, 255);
    Expect("bc1 four, index 2", out + 8, 170, 0, 85, 255);
    Expect("bc1 four, index 3", out + 12, 85, 0, 170, 255);
    Expect("bc1 four, last pixel (index 3)", out + 60, 85, 0, 170, 255);

    // BC1, three colours and transparent: c0 = 0x001F (blue) <= c1 = 0xF800 (red).
    // Index 2 = (c0 + c1)/2 = (127, 0, 127); index 3 = transparent black.
    const u8 three[8] = {0x1F, 0x00, 0x00, 0xF8, 0xE4, 0xE4, 0xE4, 0xE4};
    Gpu::Bc::DecodeBc1Block(three, out);
    Expect("bc1 three, index 0", out + 0, 0, 0, 255, 255);
    Expect("bc1 three, index 2", out + 8, 127, 0, 127, 255);
    Expect("bc1 three, index 3 transparent", out + 12, 0, 0, 0, 0);

    // A 5:6:5 middle grey: 0x8410 = r 16, g 32, b 16 -> (16<<3)|(16>>2) = 132, (32<<2)|(32>>4) = 130.
    const u8 grey[8] = {0x10, 0x84, 0x10, 0x84, 0, 0, 0, 0};
    Gpu::Bc::DecodeBc1Block(grey, out);
    Expect("bc1 565 widening", out + 0, 132, 130, 132, 255);

    // BC3, eight alphas: a0 = 255 > a1 = 0, steps (6*255)/7 = 218, 182, 145, 109, 72, 36. Pixel p
    // has alpha index p % 8: 0,1,2,3,4,5,6,7 in 3 bits each = 0xFAC688 then 0xFAC688 again.
    // Colour block four-colour even though c0 (blue) <= c1 (red): index 2 = (2*c0 + c1)/3 = (85, 0, 170).
    const u8 eight[16] = {255, 0, 0x88, 0xC6, 0xFA, 0x88, 0xC6, 0xFA, 0x1F, 0x00, 0x00, 0xF8, 0xE4, 0xE4, 0xE4, 0xE4};
    Gpu::Bc::DecodeBc3Block(eight, out);
    Expect("bc3 alpha 0", out + 0, 0, 0, 255, 255);
    Expect("bc3 alpha 1", out + 4, 255, 0, 0, 0);
    Expect("bc3 alpha 2 (218), colour index 2", out + 8, 85, 0, 170, 218);
    Expect("bc3 alpha 5 (109), colour index 1", out + 20, 255, 0, 0, 109);
    Expect("bc3 alpha 7 (36)", out + 28, 170, 0, 85, 36);

    // BC3, six alphas: a0 = 0 <= a1 = 255, steps 255/5 = 51, 102, 153, 204, then 0 and 255.
    const u8 six[16] = {0, 255, 0x88, 0xC6, 0xFA, 0x88, 0xC6, 0xFA, 0x1F, 0x00, 0x00, 0xF8, 0xE4, 0xE4, 0xE4, 0xE4};
    Gpu::Bc::DecodeBc3Block(six, out);
    Expect("bc3 six, alpha 2 (51)", out + 8, 85, 0, 170, 51);
    Expect("bc3 six, alpha 5 (204), colour index 1", out + 20, 255, 0, 0, 204);
    Expect("bc3 six, alpha 6 (0)", out + 24, 85, 0, 170, 0);
    Expect("bc3 six, alpha 7 (255)", out + 28, 170, 0, 85, 255);

    // A level 6x4 made of two BC1 blocks (the second cut to two columns): block 0 all red (indices
    // 0), block 1 all blue (c0 = blue, indices 0). Pixel (5, 3) is blue, (3, 3) red.
    const u8 level[16] = {0x00, 0xF8, 0x1F, 0x00, 0, 0, 0, 0, 0x1F, 0x00, 0x00, 0xF8, 0, 0, 0, 0};
    const std::vector<u8> pixels = Gpu::Bc::DecodeLevel(level, 6, 4, false);
    if (pixels.size() != 6 * 4 * 4) {
        ++failures;
        std::printf("FAIL: level size %zu\n", pixels.size());
    } else {
        Expect("level (3,3) red", pixels.data() + 4 * (3 * 6 + 3), 255, 0, 0, 255);
        Expect("level (5,3) blue", pixels.data() + 4 * (3 * 6 + 5), 0, 0, 255, 255);
        Expect("level (4,0) blue", pixels.data() + 4 * 4, 0, 0, 255, 255);
    }

    std::printf("%s: bc_decode_test, %d failure(s)\n", failures == 0 ? "PASS" : "FAIL", failures);
    return failures == 0 ? 0 : 1;
}
