// SPDX-License-Identifier: GPL-3.0-or-later
// The hand scanner plate's composition (gpu/prompt_pictures.cpp) on the game's own plate, offline,
// for the keyboard and mouse (key_T + mouse) or an Xbox-style controller (xbox_view + stick). The
// plate's level-0 blocks come from the game's pack (core_common 1606, or the scene's core_seaport
// 1065: BC3 512x512, rows as the game keeps them); they stay in local\, never in the repository.
//   .\tools\check.ps1 -Exe out\t\prompt_pictures_test.exe src\tests\prompt_pictures_test.cpp
//       src\gpu\prompt_pictures.cpp src\gpu\bc_decode.cpp src\base\png_read.cpp src\base\png.cpp
//   out\t\prompt_pictures_test.exe <1606 or 1065 blocks> <assets\button-icons\spray> [out.png|-] [xbox]
#include <chrono>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "base/png.h"
#include "base/png_read.h"
#include "gpu/bc_decode.h"
#include "gpu/prompt_pictures.h"

#pragma comment(lib, "ole32.lib") // base/png_read.cpp reads through Windows' imaging component

int main(int argc, char** argv) {
    if (argc < 3) {
        std::puts("usage: prompt_pictures_test <1606 or 1065 blocks> <spray folder> [out.png|-] [xbox]");
        return 2;
    }
    std::vector<u8> blocks;
    if (FILE* f = std::fopen(argv[1], "rb")) {
        u8 buffer[65536];
        for (size_t got; (got = std::fread(buffer, 1, sizeof(buffer), f)) > 0;) {
            blocks.insert(blocks.end(), buffer, buffer + got);
        }
        std::fclose(f);
    }
    if (blocks.size() != 512 * 512) { // BC3: one byte a pixel
        std::printf("FAIL: %zu bytes of blocks, want %u\n", blocks.size(), 512 * 512);
        return 1;
    }
    const std::string folder = argv[2];
    Gpu::Prompts::Image key, mouse;
    std::string error;
    const std::wstring wfolder(folder.begin(), folder.end());
    const bool xbox = argc > 4 && std::strcmp(argv[4], "xbox") == 0;
    // "press": the HUD plate's press of the touch pad, the Tab key's block alone.
    const bool press = argc > 4 && std::strcmp(argv[4], "press") == 0;
    if (!Png::Read(wfolder + (press ? L"\\white\\key_Tab.png" : xbox ? L"\\white\\xbox_view.png" : L"\\white\\key_T.png"),
                   &key.rgba, &key.width, &key.height, &error) ||
        (!press &&
         !Png::Read(wfolder + (xbox ? L"\\bare\\stick.png" : L"\\bare\\mouse.png"), &mouse.rgba, &mouse.width,
                    &mouse.height, &error))) {
        std::printf("FAIL: the symbols could not be read (%s)\n", error.c_str());
        return 1;
    }
    // "two": a prompt that wants both halves of the touch pad (two thumbs): the left half's key and
    // the right half's side by side (key_R and key_G; "two-xbox": the d-pad's up and View).
    const bool two = argc > 4 && std::strncmp(argv[4], "two", 3) == 0;
    if (two) {
        const bool pad = std::strcmp(argv[4], "two-xbox") == 0;
        if (!Png::Read(wfolder + (pad ? L"\\..\\xbox\\xbox_up.png" : L"\\white\\key_R.png"), &key.rgba, &key.width,
                       &key.height, &error) ||
            !Png::Read(wfolder + (pad ? L"\\white\\xbox_view.png" : L"\\white\\key_G.png"), &mouse.rgba, &mouse.width,
                       &mouse.height, &error)) {
            std::printf("FAIL: the two blocks could not be read (%s)\n", error.c_str());
            return 1;
        }
    }
    std::vector<u8> plate = Gpu::Bc::DecodeLevel(blocks.data(), 512, 512, true);
    const std::vector<u8> before = plate;
    const auto start = std::chrono::steady_clock::now();
    const u32 dots = Gpu::Prompts::ComposeScannerPlate(plate, 512, key, mouse, nullptr, two);
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
    // A point of the key block left of its letter (upright 0.30, 0.435 of the plate; the game's rows
    // upside down) is the block's light grey now, where the plate was dark. (0.33 until 07/12/2026:
    // with the larger four-arrow symbol the pair is wider and the block sits further left, so 0.33
    // fell on the T's stem; 0.27 until the owner's diagonal pair the same evening, which moved the
    // block right again: its body is 0.28..0.49 now, the T from 0.36, View's squares from 0.32.)
    // The block alone sits in the middle of the plate's box.
    const size_t at = 4ull * ((511 - static_cast<u32>(0.435 * 512)) * 512 + static_cast<u32>((press ? 0.5 : 0.30) * 512));
    const bool light = plate[at] > 150 && plate[at + 3] > 200 && before[at] < 100;
    size_t changed = 0;
    for (size_t i = 0; i < plate.size(); i += 4) {
        changed += plate[i] != before[i] || plate[i + 1] != before[i + 1] || plate[i + 2] != before[i + 2] ||
                   plate[i + 3] != before[i + 3];
    }
    std::printf("%s (%s): %u dots painted over, %zu of %u pixels changed, block middle %u %u %u (was %u), %.1f ms\n",
                dots > 0 && light ? "PASS" : "FAIL", xbox ? "xbox" : "keyboard", dots, changed, 512 * 512, plate[at],
                plate[at + 1], plate[at + 2], before[at], ms);
    if (argc > 3 && std::strcmp(argv[3], "-") != 0) { // upright, over dark grey, for looking at
        std::vector<u32> argb(512 * 512);
        for (u32 y = 0; y < 512; ++y) {
            for (u32 x = 0; x < 512; ++x) {
                const u8* p = plate.data() + 4ull * ((511 - y) * 512 + x);
                const auto over = [&](u32 c) { return (c * p[3] + 48u * (255u - p[3])) / 255u; };
                argb[y * 512 + x] = 0xFF000000u | (over(p[0]) << 16) | (over(p[1]) << 8) | over(p[2]);
            }
        }
        Png::Write(std::wstring(argv[3], argv[3] + std::strlen(argv[3])), argb.data(), 512, 512);
    }
    return dots > 0 && light ? 0 : 1;
}
