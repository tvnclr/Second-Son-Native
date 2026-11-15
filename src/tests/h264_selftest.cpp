// SPDX-License-Identifier: GPL-3.0-or-later
// Feeds one of the game's movie files through host/h264_decoder.h, split into access units the
// way the game's movie player splits them, and counts the pictures.
//   powershell -NoProfile -File tools\check.ps1 -Exe out\t\h264.exe src\tests\h264_selftest.cpp src\host\h264_decoder.cpp
//   out\t\h264.exe <movie.bsf>
#include <cstdio>
#include <string>
#include <vector>

#include "host/h264_decoder.h"

// The program's build links these (CMakeLists.txt); tools/check.ps1 does not.
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "mfuuid.lib")
#pragma comment(lib, "wmcodecdspuuid.lib")

int main(int argc, char** argv) {
    if (argc < 2) {
        std::printf("usage: h264 <movie.bsf>\n");
        return 2;
    }
    FILE* file = std::fopen(argv[1], "rb");
    if (file == nullptr) {
        std::printf("cannot open %s\n", argv[1]);
        return 2;
    }
    std::vector<u8> bytes;
    u8 chunk[1 << 16];
    for (size_t n; (n = std::fread(chunk, 1, sizeof(chunk), file)) != 0;) {
        bytes.insert(bytes.end(), chunk, chunk + n);
    }
    std::fclose(file);
    // NAL units start after 00 00 01.
    std::vector<size_t> starts;
    for (size_t i = 0; i + 3 < bytes.size(); ++i) {
        if (bytes[i] == 0 && bytes[i + 1] == 0 && bytes[i + 2] == 1) {
            starts.push_back(i);
        }
    }
    // A new access unit at an SEI, SPS, PPS or delimiter, or at a slice whose first macroblock is
    // 0, once the current unit has a slice.
    std::vector<std::pair<size_t, size_t>> units;
    size_t unit_start = 0;
    bool has_slice = false;
    for (size_t k = 0; k < starts.size(); ++k) {
        const size_t at = starts[k];
        const u8 type = bytes[at + 3] & 0x1F;
        const bool slice = type == 1 || type == 5;
        const bool first_mb_zero = slice && at + 4 < bytes.size() && (bytes[at + 4] & 0x80) != 0;
        const bool begins = (type >= 6 && type <= 9) || first_mb_zero;
        size_t from = at;
        if (from > 0 && bytes[from - 1] == 0) {
            from -= 1; // a four-byte start code
        }
        if (begins && has_slice) {
            units.push_back({unit_start, from});
            unit_start = from;
            has_slice = false;
        }
        has_slice = has_slice || slice;
    }
    units.push_back({unit_start, bytes.size()});
    std::printf("%zu bytes, %zu NAL units, %zu access units\n", bytes.size(), starts.size(), units.size());

    Host::H264Decoder decoder;
    std::string error;
    if (!decoder.Open(1920, 1088, &error)) {
        std::printf("Open: %s\n", error.c_str());
        return 1;
    }
    size_t pictures = 0, first = 0;
    Host::H264Decoder::Picture picture;
    for (size_t u = 0; u < units.size(); ++u) {
        if (!decoder.Push(bytes.data() + units[u].first, units[u].second - units[u].first, &error)) {
            std::printf("Push of unit %zu (%zu bytes): %s\n", u, units[u].second - units[u].first, error.c_str());
            return 1;
        }
        while (decoder.Next(&picture)) {
            if (pictures++ == 0) {
                first = u;
                std::printf("first picture after unit %zu: %ux%u at %u,%u, stride %u, coded height %u\n", u,
                            picture.width, picture.height, picture.left, picture.top, picture.stride,
                            picture.coded_height);
            }
        }
    }
    if (!decoder.Drain(&error)) {
        std::printf("Drain: %s\n", error.c_str());
        return 1;
    }
    while (decoder.Next(&picture)) {
        ++pictures;
    }
    std::printf("%zu pictures (first after unit %zu)\n", pictures, first);
    return 0;
}
