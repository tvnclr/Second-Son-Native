// SPDX-License-Identifier: GPL-3.0-or-later
// The coloured prompt pictures' repaint (gpu/prompt_pictures.cpp, RepaintSymbol) on the game's own
// pictures, offline. The level-0 blocks come from the game's packs (BC3, rows as the game keeps
// them); they stay in local\ or a scratch folder, never in the repository.
//   .\tools\check.ps1 -Exe out\t\symbol_repaint_test.exe src\tests\symbol_repaint_test.cpp
//       src\gpu\prompt_pictures.cpp src\gpu\bc_decode.cpp src\base\png_read.cpp src\base\png.cpp
//   out\t\symbol_repaint_test.exe <blocks> <width> <height> <light|saturated> <glyph.png> [out.png]
// PASS: a symbol was found, the picture changed, no opaque pixel got more see-through and no
// see-through one was painted (the shape stays the game's).
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "base/png.h"
#include "base/png_read.h"
#include "gpu/bc_decode.h"
#include "gpu/prompt_pictures.h"

#pragma comment(lib, "ole32.lib") // base/png_read.cpp reads through Windows' imaging component

int main(int argc, char** argv) {
    if (argc < 6) {
        std::puts("usage: symbol_repaint_test <blocks> <width> <height> <light|saturated> <glyph.png> [out.png]");
        return 2;
    }
    const u32 w = static_cast<u32>(std::atoi(argv[2])), h = static_cast<u32>(std::atoi(argv[3]));
    std::vector<u8> blocks;
    if (FILE* f = std::fopen(argv[1], "rb")) {
        u8 buffer[65536];
        for (size_t got; (got = std::fread(buffer, 1, sizeof(buffer), f)) > 0;) {
            blocks.insert(blocks.end(), buffer, buffer + got);
        }
        std::fclose(f);
    }
    if (blocks.size() != static_cast<size_t>(w) * h) { // BC3: one byte a pixel
        std::printf("FAIL: %zu bytes of blocks, want %u\n", blocks.size(), w * h);
        return 1;
    }
    Gpu::Prompts::Image glyph;
    std::string error;
    const std::string glyph_path = argv[5];
    if (!Png::Read(std::wstring(glyph_path.begin(), glyph_path.end()), &glyph.rgba, &glyph.width, &glyph.height, &error)) {
        std::printf("FAIL: the glyph could not be read (%s)\n", error.c_str());
        return 1;
    }
    const auto kind = std::strcmp(argv[4], "light") == 0 ? Gpu::Prompts::SymbolKind::kLight
                                                         : Gpu::Prompts::SymbolKind::kSaturated;
    std::vector<u8> picture = Gpu::Bc::DecodeLevel(blocks.data(), w, h, true);
    const std::vector<u8> before = picture;
    const double tilt = argc > 7 ? std::atof(argv[7]) : 0; // [out.png] [tilt in degrees]
    const bool found = Gpu::Prompts::RepaintSymbol(picture, w, h, kind, glyph, tilt);
    size_t changed = 0, alpha_changed = 0; // alpha: down where opaque, or up where see-through
    for (size_t i = 0; i < picture.size(); i += 4) {
        changed += std::memcmp(&picture[i], &before[i], 4) != 0;
        alpha_changed += (before[i + 3] > 200 && picture[i + 3] < before[i + 3]) ||
                         (before[i + 3] < 40 && picture[i + 3] > 120);
    }
    const bool pass = found && changed > 0 && alpha_changed == 0;
    std::printf("%s: %s, %zu of %u pixels changed, %zu pixels with the shape changed\n", pass ? "PASS" : "FAIL",
                found ? "symbol found" : "no symbol", changed, w * h, alpha_changed);
    if (argc > 6) { // upright, for looking at: the result and the game's own, over dark and light grey
        const auto write = [&](const std::vector<u8>& pixels, u32 grey, const std::string& path) {
            std::vector<u32> argb(static_cast<size_t>(w) * h);
            for (u32 y = 0; y < h; ++y) {
                for (u32 x = 0; x < w; ++x) {
                    const u8* p = pixels.data() + 4ull * ((h - 1 - y) * w + x);
                    const auto over = [&](u32 c) { return (c * p[3] + grey * (255u - p[3])) / 255u; };
                    argb[y * w + x] = 0xFF000000u | (over(p[0]) << 16) | (over(p[1]) << 8) | over(p[2]);
                }
            }
            Png::Write(std::wstring(path.begin(), path.end()), argb.data(), w, h);
        };
        const std::string out = argv[6], stem = out.substr(0, out.size() - 4);
        write(picture, 48, out);
        write(picture, 225, stem + "-light.png");
        write(before, 48, stem + "-before.png");
        write(before, 225, stem + "-before-light.png");
    }
    return pass ? 0 : 1;
}
