// SPDX-License-Identifier: GPL-3.0-or-later
#include "base/png.h"

#include <cstdio>
#include <vector>

// PNG as the specification lays it out: an 8-byte signature, then chunks of {length, type, data,
// CRC-32 of type and data}, all big-endian. IHDR describes the picture; IDAT holds a zlib stream
// of the rows, each row preceded by a filter byte (0 = none). The zlib stream here uses only
// "stored" blocks: a 5-byte header {final flag, length, ~length} before at most 65535 raw bytes,
// and an Adler-32 checksum of the raw bytes at the end.
namespace Png {
namespace {

u32 Crc32(const u8* data, size_t size, u32 crc = 0) {
    static u32 table[256];
    static bool ready = false;
    if (!ready) {
        for (u32 n = 0; n < 256; ++n) {
            u32 c = n;
            for (int k = 0; k < 8; ++k) {
                c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            }
            table[n] = c;
        }
        ready = true;
    }
    crc = ~crc;
    for (size_t i = 0; i < size; ++i) {
        crc = table[(crc ^ data[i]) & 0xFF] ^ (crc >> 8);
    }
    return ~crc;
}

void PutBe32(std::vector<u8>& out, u32 value) {
    out.push_back(static_cast<u8>(value >> 24));
    out.push_back(static_cast<u8>(value >> 16));
    out.push_back(static_cast<u8>(value >> 8));
    out.push_back(static_cast<u8>(value));
}

bool WriteChunk(std::FILE* file, const char type[4], const std::vector<u8>& data) {
    std::vector<u8> head;
    PutBe32(head, static_cast<u32>(data.size()));
    head.insert(head.end(), type, type + 4);
    u32 crc = Crc32(reinterpret_cast<const u8*>(type), 4);
    crc = Crc32(data.data(), data.size(), crc);
    std::vector<u8> tail;
    PutBe32(tail, crc);
    return std::fwrite(head.data(), 1, head.size(), file) == head.size() &&
           (data.empty() || std::fwrite(data.data(), 1, data.size(), file) == data.size()) &&
           std::fwrite(tail.data(), 1, tail.size(), file) == tail.size();
}

} // namespace

bool Write(const std::wstring& path, const u32* pixels, u32 width, u32 height) {
    if (pixels == nullptr || width == 0 || height == 0) {
        return false;
    }
    // The rows as PNG wants them: filter byte, then red, green, blue per pixel.
    std::vector<u8> raw;
    raw.reserve(static_cast<size_t>(height) * (1 + 3ull * width));
    for (u32 y = 0; y < height; ++y) {
        raw.push_back(0);
        for (u32 x = 0; x < width; ++x) {
            const u32 p = pixels[static_cast<size_t>(y) * width + x];
            raw.push_back(static_cast<u8>(p >> 16));
            raw.push_back(static_cast<u8>(p >> 8));
            raw.push_back(static_cast<u8>(p));
        }
    }
    std::vector<u8> stream;
    stream.reserve(raw.size() + raw.size() / 65535 * 5 + 16);
    stream.push_back(0x78); // zlib: deflate, 32 KiB window
    stream.push_back(0x01);
    u32 a = 1, b = 0; // Adler-32
    size_t at = 0;
    while (at < raw.size()) {
        const size_t n = raw.size() - at < 65535 ? raw.size() - at : 65535;
        stream.push_back(at + n == raw.size() ? 1 : 0);
        stream.push_back(static_cast<u8>(n));
        stream.push_back(static_cast<u8>(n >> 8));
        stream.push_back(static_cast<u8>(~n));
        stream.push_back(static_cast<u8>(~n >> 8));
        stream.insert(stream.end(), raw.begin() + static_cast<ptrdiff_t>(at),
                      raw.begin() + static_cast<ptrdiff_t>(at + n));
        for (size_t i = at; i < at + n; ++i) {
            a = (a + raw[i]) % 65521;
            b = (b + a) % 65521;
        }
        at += n;
    }
    PutBe32(stream, (b << 16) | a);

    std::FILE* file = _wfopen(path.c_str(), L"wb");
    if (file == nullptr) {
        return false;
    }
    static const u8 signature[8] = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
    std::vector<u8> header;
    PutBe32(header, width);
    PutBe32(header, height);
    header.push_back(8); // bits per channel
    header.push_back(2); // colour type: RGB
    header.push_back(0);
    header.push_back(0);
    header.push_back(0);
    const bool ok = std::fwrite(signature, 1, 8, file) == 8 && WriteChunk(file, "IHDR", header) &&
                    WriteChunk(file, "IDAT", stream) && WriteChunk(file, "IEND", {});
    std::fclose(file);
    return ok;
}

} // namespace Png
