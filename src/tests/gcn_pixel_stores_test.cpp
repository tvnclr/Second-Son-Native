// SPDX-License-Identifier: GPL-3.0-or-later
// Offline SPIR-V fixture. Pass the extracted shader record and the output module's path.
#include <cstdio>
#include <cstring>

#include "core/runtime.h"
#include "gpu/gcn_spirv.h"

namespace Kernel::Memory {
bool Readable(u64, u64) {
    return false; // The translator reads only the explicitly supplied code image.
}
} // namespace Kernel::Memory

namespace Config {
const Settings& Get() {
    static const Settings settings;
    return settings;
}
} // namespace Config

int main(int argc, char** argv) {
    if (argc != 3 && (argc != 4 || std::strcmp(argv[3], "line-flags") != 0)) {
        std::fprintf(stderr, "usage: gcn_pixel_stores_test shader-record output.spv [line-flags]\n");
        return 1;
    }
    u8 code[4096];
    FILE* file = std::fopen(argv[1], "rb");
    if (file == nullptr) {
        return 1;
    }
    const size_t size = std::fread(code, 1, sizeof(code), file);
    std::fclose(file);
    if (size == 0 || size == sizeof(code)) {
        return 1;
    }
    const Gcn::CodeImage image{0x10000, code, size};
    Gcn::SetLineFlags(argc == 4);
    Gcn::SetCodeImage(&image);
    const Gcn::ProgramInfo info = Gcn::AnalyzeProgram(image.address);
    if (!info.ok || info.hash != 0xA55DAC75 || !info.writes_memory || info.resources.textures.size() != 3 ||
        info.resources.written_buffers.size() != 1 || info.resources.written_unknown) {
        std::fprintf(stderr, "unexpected resource analysis for the bokeh shader\n");
        return 1;
    }
    Gcn::PixelSetup setup{};
    setup.input_layout = 0x301; // two interpolation weights, then screen X and Y
    setup.early_tests = 1; // the store variant must override this
    for (size_t i = 0; i < info.resources.textures.size(); ++i) {
        setup.texture_kind[i] = Gcn::kTexture2D;
    }
    const Gcn::Translation off = Gcn::TranslatePixelProgram(image.address, setup);
    setup.pixel_stores = true;
    const Gcn::Translation on = Gcn::TranslatePixelProgram(image.address, setup);
    Gcn::SetCodeImage(nullptr);
    std::printf("opt-in off: %s\n", off.ok ? "translated" : off.error.c_str());
    std::printf("opt-in on: %s\n", on.ok ? "translated" : on.error.c_str());
    if (off.ok || !on.ok || on.targets != 0 || on.reads_textures || on.stored != std::vector<u8>{2}) {
        return 1;
    }
    file = std::fopen(argv[2], "wb");
    if (file == nullptr) {
        return 1;
    }
    const size_t written = std::fwrite(on.spirv.data(), sizeof(u32), on.spirv.size(), file);
    const int closed = std::fclose(file);
    return written == on.spirv.size() && closed == 0 ? 0 : 1;
}
