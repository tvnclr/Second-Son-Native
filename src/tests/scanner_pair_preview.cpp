// SPDX-License-Identifier: GPL-3.0-or-later
// The scanner plate's pair as the port lays it (Prompts::ComposeScannerPlate), on a plain dark
// plate instead of the game's: a picture to show what the HUD will show, without the game.
//   .\tools\check.ps1 -Exe out\t\scanner_pair_preview.exe src\tests\scanner_pair_preview.cpp
//       src\gpu\prompt_pictures.cpp src\gpu\bc_decode.cpp src\base\png_read.cpp src\base\png.cpp
//   out\t\scanner_pair_preview.exe <key block.png> <bare symbol.png> <out.png>
#include <cstdio>
#include <string>
#include <vector>

#include "base/png.h"
#include "base/png_read.h"
#include "gpu/prompt_pictures.h"
#pragma comment(lib, "ole32.lib")

namespace {
bool Load(const char* path, Gpu::Prompts::Image* image) {
    std::string error;
    const std::string narrow(path);
    return Png::Read(std::wstring(narrow.begin(), narrow.end()), &image->rgba, &image->width, &image->height, &error);
}
} // namespace

int main(int argc, char** argv) {
    if (argc < 4) {
        std::puts("usage: scanner_pair_preview <key block.png> <bare symbol.png> <out.png>");
        return 1;
    }
    Gpu::Prompts::Image key, bare;
    if (!Load(argv[1], &key) || !Load(argv[2], &bare)) {
        std::puts("could not read the pictures");
        return 1;
    }
    constexpr u32 kSize = 512;
    std::vector<u8> plate(4ull * kSize * kSize);
    for (size_t i = 0; i < plate.size(); i += 4) { // a dark plate, like the game's
        plate[i] = 40, plate[i + 1] = 42, plate[i + 2] = 46, plate[i + 3] = 255;
    }
    Gpu::Prompts::ComposeScannerPlate(plate, kSize, key, bare);
    std::vector<u32> out(static_cast<size_t>(kSize) * kSize);
    for (u32 y = 0; y < kSize; ++y) { // the plate's rows are upside down
        for (u32 x = 0; x < kSize; ++x) {
            const u8* p = plate.data() + 4ull * ((kSize - 1 - y) * kSize + x);
            out[static_cast<size_t>(y) * kSize + x] = 0xFF000000u | (u32(p[0]) << 16) | (u32(p[1]) << 8) | p[2];
        }
    }
    const std::string narrow(argv[3]);
    return Png::Write(std::wstring(narrow.begin(), narrow.end()), out.data(), kSize, kSize) ? 0 : 1;
}
