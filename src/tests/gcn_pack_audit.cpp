// SPDX-License-Identifier: GPL-3.0-or-later
// Standalone CPU audit. Build with tools/check.ps1 and the four GPU sources listed in README.md.
#include <algorithm>
#include <array>
#include <bit>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <map>
#include <set>
#include <stdexcept>

#include "core/runtime.h"
#include "gpu/gcn_interp.h"
#include "gpu/gcn_spirv.h"
#include "gpu/shader_packs.h"
#include "kernel/memory.h"

namespace {
namespace Fs = std::filesystem;
namespace Packs = Gpu::ShaderPacks;

struct Span {
    const u8* code = nullptr;
    size_t bytes = 0;
    u64 Address() const { return reinterpret_cast<u64>(code); }
};

// The interpreter may read only these spans while running the synthetic fixture.
std::array<Span, 3> g_memory;
alignas(4096) const std::array<u8, 4096> kFixtureMemory{};

u64 CodeHash(Span span) {
    u64 hash = 0xCBF29CE484222325ull;
    for (size_t i = 0; i < span.bytes; ++i) {
        hash = (hash ^ span.code[i]) * 0x100000001B3ull;
    }
    return hash;
}

void KeepBytes(std::vector<u8>& bytes, Span span) {
    if (bytes.empty()) {
        bytes.assign(span.code, span.code + span.bytes);
    } else if (bytes.size() != span.bytes || std::memcmp(bytes.data(), span.code, span.bytes) != 0) {
        throw std::runtime_error("code hash collision");
    }
}

using Source = std::pair<std::wstring, u64>;
using Identity = std::pair<u32, u64>; // stage kind, FNV-1a of the code and OrbShdr
using ComputeState = std::array<u32, 5>; // RSRC1, RSRC2, X, Y, Z
using PixelState = std::array<u32, 3>; // input layout, color formats, active targets

struct Program {
    std::vector<u8> code;
    u32 orb = 0;
    std::set<u64> fetches;
    std::set<ComputeState> compute;
    std::set<PixelState> pixel;
};

struct Inventory {
    std::map<Identity, Program> programs;
    std::map<Source, Identity> sources;
    std::map<u64, std::vector<u8>> fetches;
    std::map<Source, u32> unresolved;
    size_t missing_compute_headers = 0;

    Program& Add(const std::wstring& pack, u64 offset, const Packs::OtherProgram& block) {
        const Span span{block.code, block.bytes};
        const Identity key{block.kind, CodeHash(span)};
        Program& program = programs[key];
        KeepBytes(program.code, span);
        program.orb = block.hash;
        sources.emplace(Source{pack, offset}, key);
        return program;
    }
};

void Scan(const std::wstring& root, Inventory& inventory) {
    if (!Fs::is_directory(root)) {
        throw std::runtime_error("scan root is not a directory");
    }
    size_t unreadable = 0;
    Packs::PackAudit audit;
    audit.block = [&](const std::wstring& pack, u64 offset, const Packs::OtherProgram& block) {
        inventory.Add(pack, offset, block);
        if (block.kind == 4) {
            ++inventory.missing_compute_headers;
        }
    };
    audit.compute = [&](const std::wstring& pack, u64 offset, const Packs::ComputeProgram& block) {
        inventory.Add(pack, offset, {block.code, block.bytes, 4, block.hash})
            .compute.insert({block.resources1, block.resources2, block.threads[0], block.threads[1], block.threads[2]});
    };
    audit.vertex_binding = [&](const std::wstring& pack, u64 offset, const Packs::FetchRoutine& fetch) {
        const auto source = inventory.sources.find({pack, offset});
        if (source != inventory.sources.end() && source->second.first == 1 && fetch.words != 0) {
            const Span span{fetch.code, 4ull * fetch.words};
            const u64 hash = CodeHash(span);
            KeepBytes(inventory.fetches[hash], span);
            inventory.programs.at(source->second).fetches.insert(hash);
        }
    };
    audit.pixel_binding = [&](const std::wstring& pack, u64 offset, u32 layout, u32 formats, u32 targets) {
        const auto source = inventory.sources.find({pack, offset});
        if (source != inventory.sources.end() && source->second.first == 0) {
            inventory.programs.at(source->second).pixel.insert({layout, formats, targets});
        }
    };
    audit.unreadable = [&](const std::wstring& pack) {
        std::wcerr << L"unreadable pack " << pack << L'\n';
        ++unreadable;
    };
    audit.unresolved_description = [&](const std::wstring& pack, u64 offset, u32 kind) {
        inventory.unresolved.emplace(Source{pack, offset}, kind);
    };
    const auto totals = Packs::Scan(root, {}, {}, {}, {}, {}, &audit);
    std::wcerr << root << L"\t" << totals.files << L" packs\t" << totals.bytes << L" bytes\t"
               << totals.refused << L" unpaired compute packs\n";
    for (const auto& pack : totals.refused_names) {
        std::wcerr << L"unpaired compute headers " << pack << L'\n';
    }
    if (unreadable != 0) {
        throw std::runtime_error("could not map all packs");
    }
}

Gcn::ComputeSetup ComputeSetupOf(const ComputeState& state) {
    Gcn::ComputeSetup setup{};
    std::copy_n(state.begin() + 2, 3, setup.threads);
    setup.group_number_axes = (state[1] >> 7) & 7;
    setup.first_system_register = (state[1] >> 1) & 31;
    setup.shared_words = std::min(((state[1] >> 15) & 511) * 128, 8192u);
    std::ranges::fill(setup.texture_kind, Gcn::kTexture2D);
    return setup;
}

Gcn::PixelSetup PixelSetupOf(const PixelState& state, const Gcn::ProgramInfo& info) {
    Gcn::PixelSetup setup{};
    for (u32 i = 0; i < 32; ++i) {
        setup.input_control[i] = i;
    }
    setup.input_layout = state[0];
    setup.export_formats = state[1];
    setup.targets = state[2];
    setup.linear_attributes = 1;
    setup.whole_attributes = 1;
    setup.pixel_stores = info.writes_memory ||
        std::ranges::any_of(info.uses, [](const Gcn::ImageUse& use) { return (use.how & Gcn::kUseStore) != 0; });
    std::ranges::fill(setup.texture_kind, Gcn::kTexture2D);
    return setup;
}

struct Result {
    Gcn::Translation translation;
    Gcn::RunReport interpreter;
    std::array<float, 4> position{};
    size_t writes = 0;
    bool missing_fetch = false;
};

Result Probe(u32 kind, const Program& program, Span routine, const PixelState& pixel, const ComputeState& compute) {
    const Span shader{program.code.data(), program.code.size()};
    // The interpreter checks up to three words at its PC even for a one-word fetch return.
    const Span padded_fetch{routine.code, routine.bytes ? routine.bytes + 8 : 0};
    g_memory = {shader, padded_fetch, Span{kFixtureMemory.data(), kFixtureMemory.size()}};
    Gcn::ComputeMemory memory;
    memory.low = g_memory[2].Address();
    memory.high = memory.low + kFixtureMemory.size();
    memory.global_store.resize(Gcn::kGlobalStoreWords);
    const Gcn::CodeImage fetch_image{routine.Address(), routine.code, routine.bytes};
    const Gcn::CodeImage image{shader.Address(), shader.code, shader.bytes, routine.bytes ? &fetch_image : nullptr};
    Gcn::SetCodeImage(&image);
    Result result;
    if (kind == 1) {
        u32 user[16]{};
        const auto layout = Gcn::AnalyzeVertexProgram(image.address, user);
        if (layout.call_register >= 0 && routine.bytes != 0) {
            user[layout.call_register] = static_cast<u32>(fetch_image.address);
            user[layout.call_register + 1] = static_cast<u32>(fetch_image.address >> 32);
        }
        u8 texture_kinds[Gcn::kMaxProgramTextures]{};
        std::fill_n(texture_kinds, Gcn::kMaxVertexTextures, Gcn::kTexture2D);
        result.translation = Gcn::TranslateVertexProgram(image.address, user, false, nullptr, texture_kinds);
        result.missing_fetch = layout.call_register >= 0 && routine.bytes == 0;
        result.interpreter = Gcn::RunVertexProgram(image.address, user, 0, 0, result.position.data(),
                                                   nullptr, nullptr, &memory);
    } else if (kind == 0) {
        const auto info = Gcn::AnalyzeProgram(image.address);
        result.translation = Gcn::TranslatePixelProgram(image.address, PixelSetupOf(pixel, info));
        Gcn::PixelRun run{};
        run.program = image.address;
        run.step_limit = 20000;
        result.interpreter = Gcn::RunPixelFragment(run, 0, memory);
    } else {
        const auto setup = ComputeSetupOf(compute);
        result.translation = Gcn::TranslateComputeProgram(image.address, setup);
        Gcn::ComputeRun run{};
        run.program = image.address;
        run.step_limit = 20000;
        std::ranges::copy(setup.threads, run.threads);
        run.group_number_axes = setup.group_number_axes;
        run.first_system_register = setup.first_system_register;
        run.shared_words = setup.shared_words;
        constexpr u32 kZero[3]{};
        result.interpreter = Gcn::RunComputeThread(run, kZero, kZero, 0, memory);
    }
    Gcn::SetCodeImage(nullptr);
    result.writes = memory.written.size();
    return result;
}

void Record(std::ostream& report, const Fs::path& output, Identity id, const Program& program,
            u64 fetch_id, Span fetch, const PixelState& pixel, const ComputeState& compute, const char* fixture) {
    const Result result = Probe(id.first, program, fetch, pixel, compute);
    const auto& translation = result.translation;
    const auto& run = result.interpreter;
    static size_t next_module = 0;
    std::string module;
    if (translation.ok) {
        module = std::to_string(++next_module) + ".spv";
        std::ofstream stream(output / module, std::ios::binary);
        stream.write(reinterpret_cast<const char*>(translation.spirv.data()), translation.spirv.size() * sizeof(u32));
        stream.close();
        if (!stream) {
            throw std::runtime_error("could not write SPIR-V");
        }
    }
    char instruction[32]{};
    if (run.status == Gcn::RunStatus::UnknownInstruction) {
        Gcn::InstructionClassName(Gcn::InstructionClass(run.word), instruction, sizeof(instruction));
    }
    report << id.first << '\t' << std::hex << id.second << '\t' << program.orb << '\t' << std::dec
           << program.code.size() << '\t' << fixture << '\t' << std::hex << fetch_id;
    for (const u32 field : pixel) {
        report << '\t' << field;
    }
    for (const u32 field : compute) {
        report << '\t' << field;
    }
    report << '\t' << reinterpret_cast<u64>(program.code.data()) << '\t'
           << (translation.ok ? "translated" : result.missing_fetch ? "missing fetch binding" : "refused") << '\t'
           << translation.error << '\t' << module << '\t' << translation.reads_textures << '\t'
           << Gcn::StatusName(run.status) << '\t' << instruction << '\t' << run.word << '\t' << run.offset << '\t'
           << std::dec << run.steps << '\t' << result.writes;
    if (id.first == 1 && run.status == Gcn::RunStatus::Ok) {
        for (float component : result.position) {
            report << '\t' << std::hex << std::bit_cast<u32>(component);
        }
    }
    report << '\n';
}
} // namespace

namespace Config {
const Settings& Get() {
    static const Settings settings;
    return settings;
}
} // namespace Config

namespace Kernel::Memory {
bool Find(u64 address, Mapping* out) {
    for (const Span range : g_memory) {
        if (address >= range.Address() && address - range.Address() < range.bytes) {
            *out = {};
            out->address = range.Address();
            out->size = range.bytes;
            return true;
        }
    }
    return false;
}

bool Readable(u64 address, u64 size) {
    Mapping mapping;
    return Find(address, &mapping) && size <= mapping.size - (address - mapping.address);
}
} // namespace Kernel::Memory

int wmain(int argc, wchar_t** argv) {
    if (argc < 3) {
        std::cerr << "usage: gcn_pack_audit new-output-directory pack-root [pack-root ...]\n";
        return 1;
    }
    try {
        const Fs::path output = argv[1];
        if (!Fs::create_directories(output)) {
            throw std::runtime_error("output directory already exists");
        }
        Inventory inventory;
        for (int i = 2; i < argc; ++i) {
            Scan(Fs::absolute(argv[i]).wstring(), inventory);
        }
        for (auto& [hash, fetch] : inventory.fetches) {
            fetch.resize(fetch.size() + 8);
        }
        std::ofstream sources(output / "sources.tsv");
        sources.exceptions(std::ios::badbit | std::ios::failbit);
        sources << "stage\tcode_hash\tfile_offset_hex\tpack\n";
        for (const auto& [source, id] : inventory.sources) {
            const auto path = Fs::path(source.first).generic_u8string();
            sources << std::dec << id.first << '\t' << std::hex << id.second << '\t' << source.second << '\t'
                    << reinterpret_cast<const char*>(path.c_str()) << '\n';
        }
        sources.close();
        std::ofstream unresolved(output / "unresolved.tsv");
        unresolved.exceptions(std::ios::badbit | std::ios::failbit);
        unresolved << "stage\tdescription_offset_hex\tpack\n";
        for (const auto& [source, kind] : inventory.unresolved) {
            const auto path = Fs::path(source.first).generic_u8string();
            unresolved << std::dec << kind << '\t' << std::hex << source.second << '\t'
                       << reinterpret_cast<const char*>(path.c_str()) << '\n';
        }
        unresolved.close();
        std::cerr << inventory.sources.size() << " program occurrences, " << inventory.programs.size()
                  << " distinct blocks, " << inventory.missing_compute_headers << " compute occurrences without headers, "
                  << inventory.unresolved.size() << " descriptions without a code span\n";
        std::ofstream report(output / "programs.tsv");
        report.exceptions(std::ios::badbit | std::ios::failbit);
        report << "stage\tcode_hash\torb_hash\tbytes\tfixture\tfetch_hash\tps_layout\tps_formats\tps_targets\t"
                  "cs_rsrc1\tcs_rsrc2\tcs_x\tcs_y\tcs_z\taddress_hex\ttranslation\tdiagnostic\tmodule\t"
                  "texture_read_omitted\tinterpreter\tinterp_instruction\tinterp_word_hex\tinterp_offset_hex\t"
                  "interp_steps\twords_written\tpos_x_hex\tpos_y_hex\tpos_z_hex\tpos_w_hex\n";
        for (const auto& [id, program] : inventory.programs) {
            if (id.first == 0) {
                if (program.pixel.empty()) {
                    Record(report, output, id, program, 0, {}, {2, 0x44444444, 0xFF}, {}, "generic_pixel");
                }
                for (const auto& state : program.pixel) {
                    Record(report, output, id, program, 0, {}, state, {}, "material_pixel");
                }
            } else if (id.first == 1) {
                if (program.fetches.empty()) {
                    Record(report, output, id, program, 0, {}, {}, {}, "no_packed_fetch");
                }
                for (const auto hash : program.fetches) {
                    const auto& bytes = inventory.fetches.at(hash);
                    Record(report, output, id, program, hash, {bytes.data(), bytes.size() - 8}, {}, {}, "material_vertex");
                }
            } else if (id.first == 4) {
                if (program.compute.empty()) {
                    Record(report, output, id, program, 0, {}, {}, {0, 0, 1, 1, 1}, "generic_compute");
                }
                for (const auto& state : program.compute) {
                    Record(report, output, id, program, 0, {}, {}, state, "packed_compute");
                }
            }
        }
        report.close();
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
