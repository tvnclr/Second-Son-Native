// SPDX-License-Identifier: GPL-3.0-or-later
#include "libs/gnm_census.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "base/log.h"
#include "core/runtime.h"
#include "gpu/gcn_spirv.h"
#include "kernel/memory.h"
#include "libs/gnm_pm4.h"

// Register numbers used below are the GPU's (AMD's public lists for this family), relative to the
// start of their space:
//
//   context   0x318 + 15 * n  colour target n: base address >> 8; +1 pitch (tiles of 8 pixels,
//                             minus one, bits 0..10); +2 slice (tiles of 64 pixels, minus one,
//                             bits 0..21); +4 info (bits 2..6 format, 8..10 number type)
//             0x010 depth info (bits 0..1 format), 0x014 depth write base >> 8, 0x015 the
//             stencil's, 0x011 stencil info (bit 0: there is one),
//             0x200 depth control (bit 0 stencil test, 1 depth test, 2 depth write, 4..6 compare
//             function), 0x1E0 + n blending of colour target n (bit 30: on), 0x205 bits 0..1
//             which faces are culled
//             0x016 depth size (bits 0..10 pitch tiles - 1, bits 11..21 height tiles - 1)
//             0x00D screen scissor bottom-right (x in bits 0..15, y in bits 16..31)
//             0x08E which colour targets and channels are written
//   shader    program address >> 8 of each stage at the kSh...PgmLo numbers of gnm_pm4.h
//   user      0x242 primitive type
//
// A shader program is GPU machine code followed by a 28-byte description: "OrbShdr", a version
// byte, a word whose bits 8..31 are the code length in bytes, four bytes of usage information,
// two hash words and a CRC. The second word of the code holds the distance to it: the
// description starts (that word + 1) * 8 bytes after the start of the code.
namespace Gpu::Census {
namespace {

constexpr const char* kLog = "gpu.census";
constexpr u32 kSpaceSize = 0x400;
constexpr u32 kMaxShaderBytes = 1u << 20;

struct ShaderInfo {
    const char* stage;
    u32 length;
    u32 hash0, hash1, crc;
    u64 uses;
    bool readable;
};

// A texture some program of a pass reads or writes.
struct Read {
    u32 w[8];
    u8 how;
    u32 count;
};

struct Pass {
    std::map<u64, Read> reads; // by address
    u32 unreadable_programs = 0;
    std::set<u32> primitives, depth_controls, blends, culls, render_controls, colour_controls;
    u64 stencil;
    u64 colour[8];
    u32 colour_info[8];
    u64 depth;
    u32 depth_info;
    u32 target_mask;
    u32 width, height;
    u32 draws;
    u64 indices;
    std::map<u64, u32> vertex_shaders, pixel_shaders;
    u32 first_draw;
    bool geometry, tessellation;
};

struct Dispatch {
    u64 program;
    u32 threads[3];
    size_t after_pass; // number of passes begun before it
    u32 after_draw;
    std::map<u64, Read> reads;
    bool writes_memory;
    std::string error;
    u32 instructions;
};

struct State {
    bool enabled = false;
    bool done = false;
    std::map<u64, Gcn::ProgramInfo> infos; // by program address
    std::vector<Dispatch> dispatch_list;
    u32 target_frame = 0;
    u32 frame = 1; // frames are numbered from 1; a flip ends the current one

    u32 sh[kSpaceSize] = {};
    u32 ctx[kSpaceSize] = {};
    u32 uconfig[kSpaceSize] = {};

    std::map<u64, ShaderInfo> shaders; // whole run, by program address
    // The frame under study.
    std::map<u32, u32> packets;                      // op -> count
    std::map<u32, u32> writes_sh, writes_ctx, writes_uconfig, writes_config;
    std::vector<Pass> passes;
    u32 draws = 0, dispatches = 0, compute_queue_dispatches = 0;
    std::map<u64, u32> compute_shaders;
    u64 words = 0;
};

State& GetState() {
    static State* state = new State;
    return *state;
}

std::wstring CaptureDir() {
    return Config::Get().root_dir + L"\\local\\captures";
}

const char* OpName(u32 op) {
    switch (op) {
    case Pm4::kOpNop: return "NOP";
    case Pm4::kOpSetBase: return "SET_BASE";
    case Pm4::kOpClearState: return "CLEAR_STATE";
    case Pm4::kOpIndexBufferSize: return "INDEX_BUFFER_SIZE";
    case Pm4::kOpDispatchDirect: return "DISPATCH_DIRECT";
    case Pm4::kOpDispatchIndirect: return "DISPATCH_INDIRECT";
    case Pm4::kOpCondExec: return "COND_EXEC";
    case Pm4::kOpDrawIndirect: return "DRAW_INDIRECT";
    case Pm4::kOpDrawIndexIndirect: return "DRAW_INDEX_INDIRECT";
    case Pm4::kOpIndexBase: return "INDEX_BASE";
    case Pm4::kOpDrawIndex2: return "DRAW_INDEX_2";
    case Pm4::kOpContextControl: return "CONTEXT_CONTROL";
    case Pm4::kOpIndexType: return "INDEX_TYPE";
    case Pm4::kOpDrawIndirectMulti: return "DRAW_INDIRECT_MULTI";
    case Pm4::kOpDrawIndexAuto: return "DRAW_INDEX_AUTO";
    case Pm4::kOpNumInstances: return "NUM_INSTANCES";
    case Pm4::kOpDrawIndexOffset2: return "DRAW_INDEX_OFFSET_2";
    case Pm4::kOpWriteData: return "WRITE_DATA";
    case Pm4::kOpDrawIndexIndirectMulti: return "DRAW_INDEX_INDIRECT_MULTI";
    case Pm4::kOpMemSemaphore: return "MEM_SEMAPHORE";
    case Pm4::kOpWaitRegMem: return "WAIT_REG_MEM";
    case Pm4::kOpIndirectBuffer: return "INDIRECT_BUFFER";
    case Pm4::kOpCopyData: return "COPY_DATA";
    case Pm4::kOpEventWrite: return "EVENT_WRITE";
    case Pm4::kOpEventWriteEop: return "EVENT_WRITE_EOP";
    case Pm4::kOpEventWriteEos: return "EVENT_WRITE_EOS";
    case Pm4::kOpReleaseMem: return "RELEASE_MEM";
    case Pm4::kOpDmaData: return "DMA_DATA";
    case Pm4::kOpAcquireMem: return "ACQUIRE_MEM";
    case Pm4::kOpRewind: return "REWIND";
    case Pm4::kOpSetConfigReg: return "SET_CONFIG_REG";
    case Pm4::kOpSetContextReg: return "SET_CONTEXT_REG";
    case Pm4::kOpSetShReg: return "SET_SH_REG";
    case Pm4::kOpSetQueueReg: return "SET_QUEUE_REG";
    case Pm4::kOpSetUconfigReg: return "SET_UCONFIG_REG";
    case Pm4::kOpDrawIndexIndirectCountMulti: return "DRAW_INDEX_INDIRECT_COUNT_MULTI";
    default: return "?";
    }
}

const char* ColourFormatName(u32 format) {
    static const char* const names[] = {
        "none",     "8",        "16",      "8_8",     "32",        "16_16",  "10_11_11", "11_11_10",
        "10_10_10_2", "2_10_10_10", "8_8_8_8", "32_32",  "16_16_16_16", "?13",    "32_32_32_32", "?15",
        "5_6_5",    "1_5_5_5",  "5_5_5_1", "4_4_4_4", "8_24",      "24_8",   "X24_8_32F"};
    return format < std::size(names) ? names[format] : "?";
}

const char* NumberTypeName(u32 type) {
    static const char* const names[] = {"unorm", "snorm", "uscaled", "sscaled",
                                        "uint",  "sint",  "srgb",    "float"};
    return names[type & 7];
}

u64 ProgramAddress(const State& s, u32 lo_register) {
    return (static_cast<u64>(s.sh[lo_register]) << 8) |
           (static_cast<u64>(s.sh[lo_register + 1] & 0xFF) << 40);
}

bool Readable(u64 address, u64 size) {
    Kernel::Memory::Mapping mapping;
    return Kernel::Memory::Find(address, &mapping) && !mapping.reserved_only &&
           address + size <= mapping.address + mapping.size;
}

// Notes a shader program the first time it is seen and saves its bytes.
void NoteShader(State& s, const char* stage, u64 address) {
    if (address == 0) {
        return;
    }
    auto found = s.shaders.find(address);
    if (found != s.shaders.end()) {
        found->second.uses += 1;
        return;
    }
    ShaderInfo info{stage, 0, 0, 0, 0, 1, false};
    if (Readable(address, 8)) {
        const u32* code = reinterpret_cast<const u32*>(address);
        const u64 description = address + (static_cast<u64>(code[1]) + 1) * 8;
        if (code[1] < kMaxShaderBytes / 8 && Readable(description, 28) &&
            std::memcmp(reinterpret_cast<const void*>(description), "OrbShdr", 7) == 0) {
            const u32* words = reinterpret_cast<const u32*>(description);
            info.length = words[2] >> 8;
            info.hash0 = words[4];
            info.hash1 = words[5];
            info.crc = words[6];
            info.readable = true;
            const u64 total = description + 28 - address;
            if (total <= kMaxShaderBytes) {
                std::error_code ignored;
                const std::wstring folder = CaptureDir() + L"\\shaders";
                std::filesystem::create_directories(folder, ignored);
                wchar_t name[96];
                std::swprintf(name, std::size(name), L"\\%hs_%08x_%08x.bin", stage, info.hash0,
                              info.crc);
                if (std::FILE* file = _wfopen((folder + name).c_str(), L"wb")) {
                    std::fwrite(reinterpret_cast<const void*>(address), 1, total, file);
                    std::fclose(file);
                }
            }
        }
    }
    s.shaders.emplace(address, info);
}

// Notes the textures `program` uses with the user data it has now. False when the program's code
// could not be followed.
bool NoteReads(State& s, u64 program, const u32* user_data, std::map<u64, Read>* reads,
               const Gcn::ProgramInfo** info_out = nullptr) {
    if (program == 0) {
        return true;
    }
    auto found = s.infos.find(program);
    if (found == s.infos.end()) {
        found = s.infos.emplace(program, Gcn::AnalyzeProgram(program)).first;
    }
    const Gcn::ProgramInfo& info = found->second;
    if (info_out != nullptr) {
        *info_out = &info;
    }
    std::vector<Gcn::TextureWords> textures;
    std::vector<Gcn::SamplerWords> samplers;
    if (!info.ok || !Gcn::ReadResources(info.resources, user_data, &textures, &samplers)) {
        return false;
    }
    for (const Gcn::ImageUse& use : info.uses) {
        if (use.texture < 0 || static_cast<size_t>(use.texture) >= textures.size()) {
            Read& unknown = (*reads)[0];
            unknown.how |= use.how;
            unknown.count += 1;
            continue;
        }
        const Gcn::TextureWords& t = textures[use.texture];
        const u64 address = (static_cast<u64>(t.w[0]) | (static_cast<u64>(t.w[1] & 0x3F) << 32)) << 8;
        Read& read = (*reads)[address];
        std::memcpy(read.w, t.w, sizeof(read.w));
        read.how |= use.how;
        read.count += 1;
    }
    return true;
}

void OnDraw(State& s, u32 op, const u32* body, u32 body_words) {
    const u64 vs = ProgramAddress(s, Pm4::kShPgmLoVs);
    const u64 ps = ProgramAddress(s, Pm4::kShPgmLoPs);
    const u64 gs = ProgramAddress(s, Pm4::kShPgmLoGs);
    const u64 es = ProgramAddress(s, Pm4::kShPgmLoEs);
    const u64 hs = ProgramAddress(s, Pm4::kShPgmLoHs);
    const u64 ls = ProgramAddress(s, Pm4::kShPgmLoLs);
    NoteShader(s, "vs", vs);
    NoteShader(s, "ps", ps);
    NoteShader(s, "gs", gs);
    NoteShader(s, "es", es);
    NoteShader(s, "hs", hs);
    NoteShader(s, "ls", ls);
    if (s.frame != s.target_frame) {
        return;
    }
    Pass key{};
    key.target_mask = s.ctx[0x08E];
    for (u32 n = 0; n < 8; ++n) {
        const bool written = ((key.target_mask >> (4 * n)) & 0xF) != 0;
        key.colour[n] = written ? static_cast<u64>(s.ctx[0x318 + 15 * n]) << 8 : 0;
        key.colour_info[n] = written ? s.ctx[0x31C + 15 * n] : 0;
    }
    key.depth_info = s.ctx[0x010];
    key.depth = (key.depth_info & 3) != 0 ? static_cast<u64>(s.ctx[0x014]) << 8 : 0;
    key.stencil = (s.ctx[0x011] & 1) != 0 ? static_cast<u64>(s.ctx[0x015]) << 8 : 0;
    const bool same = !s.passes.empty() &&
                      std::memcmp(s.passes.back().colour, key.colour, sizeof(key.colour)) == 0 &&
                      s.passes.back().depth == key.depth;
    if (!same) {
        key.width = s.ctx[0x00D] & 0xFFFF;
        key.height = s.ctx[0x00D] >> 16;
        key.first_draw = s.draws;
        s.passes.push_back(key);
    }
    Pass& pass = s.passes.back();
    pass.draws += 1;
    pass.primitives.insert(s.uconfig[0x242]);
    pass.depth_controls.insert(s.ctx[0x200]);
    pass.blends.insert(s.ctx[0x1E0]);
    pass.culls.insert(s.ctx[0x205] & 3);
    pass.render_controls.insert(s.ctx[0x000]);
    pass.colour_controls.insert(s.ctx[0x202]);
    if (!NoteReads(s, ps, &s.sh[Pm4::kShPgmLoPs + 4], &pass.reads)) {
        pass.unreadable_programs += 1;
    }
    pass.vertex_shaders[vs] += 1;
    pass.pixel_shaders[ps] += 1;
    pass.geometry |= gs != 0 && s.ctx[0x290] != 0; // VGT_SHADER_STAGES_EN
    pass.tessellation |= hs != 0 && (s.ctx[0x2D5] & 3) != 0;
    u64 indices = 0;
    if (op == Pm4::kOpDrawIndex2 && body_words >= 4) {
        indices = body[3];
    } else if (op == Pm4::kOpDrawIndexAuto && body_words >= 1) {
        indices = body[0];
    } else if (op == Pm4::kOpDrawIndexOffset2 && body_words >= 3) {
        indices = body[2];
    }
    pass.indices += indices;
    s.draws += 1;
}

void WriteHistogram(std::FILE* out, const char* title, const std::map<u32, u32>& writes) {
    std::fprintf(out, "\n%s: %zu distinct registers\n", title, writes.size());
    u32 column = 0;
    for (const auto& [reg, count] : writes) {
        std::fprintf(out, "  0x%03x x%-6u", reg, count);
        if (++column % 6 == 0) {
            std::fprintf(out, "\n");
        }
    }
    if (column % 6 != 0) {
        std::fprintf(out, "\n");
    }
}

void WriteReport(State& s) {
    std::error_code ignored;
    std::filesystem::create_directories(CaptureDir(), ignored);
    wchar_t name[64];
    std::swprintf(name, std::size(name), L"\\frame-%u.txt", s.target_frame);
    std::FILE* out = _wfopen((CaptureDir() + name).c_str(), L"w");
    if (out == nullptr) {
        LOG_ERROR(kLog, "cannot write the census report");
        return;
    }
    std::fprintf(out, "Census of frame %u\n", s.target_frame);
    std::fprintf(out, "%llu command words, %u draws in %zu passes, %u dispatches in the graphics "
                      "stream, %u on compute queues\n",
                 s.words, s.draws, s.passes.size(), s.dispatches, s.compute_queue_dispatches);

    std::fprintf(out, "\nPackets by operation:\n");
    for (const auto& [op, count] : s.packets) {
        std::fprintf(out, "  0x%02x %-32s %u\n", op, OpName(op), count);
    }

    // Where each target address is written: for a read, the last pass before the reader, or
    // failing that the last pass of the frame (the picture then comes from the frame before).
    struct Writer {
        size_t pass;
        std::string what;
    };
    std::map<u64, std::vector<Writer>> writers;
    for (size_t i = 0; i < s.passes.size(); ++i) {
        const Pass& p = s.passes[i];
        for (u32 n = 0; n < 8; ++n) {
            if (p.colour[n] != 0) {
                writers[p.colour[n]].push_back(Writer{i, "colour " + std::to_string(n)});
            }
        }
        if (p.depth != 0) {
            writers[p.depth].push_back(Writer{i, "depth"});
        }
        if (p.stencil != 0) {
            writers[p.stencil].push_back(Writer{i, "stencil"});
        }
    }
    std::map<u64, std::string> computed; // textures a dispatch stored into
    const auto origin = [&](u64 address, size_t reader) -> std::string {
        const auto found = writers.find(address);
        if (found != writers.end()) {
            const Writer* last = nullptr;
            for (const Writer& w : found->second) {
                if (w.pass < reader) {
                    last = &w;
                }
            }
            char text[96];
            if (last != nullptr) {
                std::snprintf(text, sizeof(text), "<- %s of pass %zu", last->what.c_str(), last->pass + 1);
            } else {
                std::snprintf(text, sizeof(text), "<- %s of pass %zu, frame before",
                              found->second.back().what.c_str(), found->second.back().pass + 1);
            }
            return text;
        }
        const auto stored = computed.find(address);
        return stored != computed.end() ? stored->second : std::string();
    };
    const auto print_reads = [&](const std::map<u64, Read>& reads, size_t reader, bool all) {
        u32 others = 0;
        for (const auto& [address, read] : reads) {
            const std::string from = origin(address, reader);
            if (from.empty() && !all && (read.how & Gcn::kUseStore) == 0) {
                ++others;
                continue;
            }
            const u32* w = read.w;
            std::fprintf(out, "       %s%s%s%s%s%s 0x%llx  type %u, %ux%u, format %u/%u, arrangement %u, "
                              "levels %u..%u  x%u  %s\n",
                         (read.how & Gcn::kUseSample) != 0 ? "sample " : "",
                         (read.how & Gcn::kUseCompare) != 0 ? "compare " : "",
                         (read.how & Gcn::kUseLoad) != 0 ? "load " : "",
                         (read.how & Gcn::kUseGather) != 0 ? "gather " : "",
                         (read.how & Gcn::kUseStore) != 0 ? "STORE " : "",
                         (read.how & Gcn::kUseOther) != 0 ? "other " : "", address, w[3] >> 28,
                         (w[2] & 0x3FFF) + 1, ((w[2] >> 14) & 0x3FFF) + 1, (w[1] >> 20) & 0x3F,
                         (w[1] >> 26) & 0xF, (w[3] >> 20) & 0x1F, (w[3] >> 12) & 0xF, (w[3] >> 16) & 0xF,
                         read.count, from.c_str());
        }
        if (others != 0) {
            std::fprintf(out, "       + %u texture(s) that no pass of this frame draws into\n", others);
        }
    };
    const auto print_set = [&](const char* title, const std::set<u32>& values) {
        std::fprintf(out, "       %s:", title);
        u32 shown = 0;
        for (const u32 value : values) {
            if (++shown > 6) {
                std::fprintf(out, " ...");
                break;
            }
            std::fprintf(out, " %#x", value);
        }
        std::fprintf(out, "\n");
    };
    size_t next_dispatch = 0;
    const auto print_dispatches = [&](size_t passes_begun) {
        for (; next_dispatch < s.dispatch_list.size() &&
               s.dispatch_list[next_dispatch].after_pass <= passes_begun;
             ++next_dispatch) {
            const Dispatch& d = s.dispatch_list[next_dispatch];
            std::fprintf(out, "  -- dispatch (after draw #%u): program 0x%llx, %u instructions, threads "
                              "%ux%ux%u%s%s%s\n",
                         d.after_draw, d.program, d.instructions, d.threads[0], d.threads[1], d.threads[2],
                         d.writes_memory ? ", writes memory through buffers" : "",
                         d.error.empty() ? "" : ", NOT FOLLOWED: ", d.error.c_str());
            print_reads(d.reads, passes_begun, true);
            for (const auto& [address, read] : d.reads) {
                if ((read.how & Gcn::kUseStore) != 0) {
                    char text[64];
                    std::snprintf(text, sizeof(text), "<- stored by dispatch after draw #%u", d.after_draw);
                    computed[address] = text;
                }
            }
        }
    };

    std::fprintf(out, "\nPasses, in order (a pass = consecutive draws to the same targets):\n");
    for (size_t i = 0; i < s.passes.size(); ++i) {
        const Pass& p = s.passes[i];
        print_dispatches(i);
        std::fprintf(out, "%3zu. draws %5u (from #%u), %8llu indices, screen %ux%u, %zu VS, %zu PS%s%s\n",
                     i + 1, p.draws, p.first_draw, p.indices, p.width, p.height,
                     p.vertex_shaders.size(), p.pixel_shaders.size(), p.geometry ? ", GS" : "",
                     p.tessellation ? ", tessellation" : "");
        for (u32 n = 0; n < 8; ++n) {
            if (p.colour[n] != 0) {
                const u32 info = p.colour_info[n];
                std::fprintf(out, "       colour %u at 0x%llx  %s %s (info 0x%08x)\n", n,
                             p.colour[n], ColourFormatName((info >> 2) & 0x1F),
                             NumberTypeName((info >> 8) & 7), info);
            }
        }
        if (p.depth != 0) {
            std::fprintf(out, "       depth at 0x%llx  format %u (info 0x%08x)\n", p.depth,
                         p.depth_info & 3, p.depth_info);
        }
        if (p.stencil != 0) {
            std::fprintf(out, "       stencil at 0x%llx\n", p.stencil);
        }
        print_set("primitive types", p.primitives);
        print_set("depth control", p.depth_controls);
        print_set("blend of target 0", p.blends);
        print_set("culling", p.culls);
        print_set("depth render control", p.render_controls);
        print_set("colour control", p.colour_controls);
        if (p.unreadable_programs != 0) {
            std::fprintf(out, "       %u draw(s) whose pixel program could not be followed\n",
                         p.unreadable_programs);
        }
        print_reads(p.reads, i, false);
    }
    print_dispatches(s.passes.size() + 1);

    std::map<std::string, u32> per_stage;
    u32 unreadable = 0;
    for (const auto& [address, info] : s.shaders) {
        per_stage[info.stage] += 1;
        unreadable += info.readable ? 0 : 1;
    }
    std::fprintf(out, "\nShader programs seen from the start of the run to the end of this frame: "
                      "%zu (%u without a readable description)\n",
                 s.shaders.size(), unreadable);
    for (const auto& [stage, count] : per_stage) {
        std::fprintf(out, "  %s: %u\n", stage.c_str(), count);
    }
    std::fprintf(out, "\n  stage  address         bytes  hash0    hash1    crc      uses\n");
    for (const auto& [address, info] : s.shaders) {
        std::fprintf(out, "  %-5s  0x%012llx %6u  %08x %08x %08x %llu\n", info.stage, address,
                     info.length, info.hash0, info.hash1, info.crc, info.uses);
    }

    WriteHistogram(out, "Context registers written", s.writes_ctx);
    WriteHistogram(out, "Shader registers written", s.writes_sh);
    WriteHistogram(out, "User-config registers written", s.writes_uconfig);
    WriteHistogram(out, "Config registers written", s.writes_config);
    std::fclose(out);
    LOG_INFO(kLog, "frame %u: %u draws in %zu passes, %zu shader programs so far; report in "
                   "local\\captures\\frame-%u.txt",
             s.target_frame, s.draws, s.passes.size(), s.shaders.size(), s.target_frame);
}

} // namespace

bool Enabled() {
    static const bool configured = [] {
        State& s = GetState();
        s.target_frame = Config::Get().frame_census;
        s.enabled = s.target_frame != 0;
        if (s.enabled) {
            LOG_INFO(kLog, "census of frame %u is on", s.target_frame);
        }
        return s.enabled;
    }();
    return configured && !GetState().done;
}

void OnPacket(bool compute, u32 header, const u32* body, u32 body_words) {
    State& s = GetState();
    const u32 op = Pm4::PacketOp(header);
    const bool in_frame = s.frame == s.target_frame && !compute;
    if (in_frame) {
        s.packets[op] += 1;
        s.words += 1 + body_words;
    }
    switch (op) {
    case Pm4::kOpSetShReg:
    case Pm4::kOpSetContextReg:
    case Pm4::kOpSetUconfigReg:
    case Pm4::kOpSetConfigReg: {
        if (body_words < 2 || compute) {
            // Compute queues have their own register state; only their shaders are noted.
            if (compute && op == Pm4::kOpSetShReg && body_words >= 3 &&
                (body[0] & 0xFFFF) == Pm4::kShComputePgmLo) {
                NoteShader(s, "cs", (static_cast<u64>(body[1]) << 8) |
                                        (static_cast<u64>(body[2] & 0xFF) << 40));
            }
            break;
        }
        const u32 first = body[0] & 0xFFFF;
        u32* space = op == Pm4::kOpSetShReg        ? s.sh
                     : op == Pm4::kOpSetContextReg ? s.ctx
                     : op == Pm4::kOpSetUconfigReg ? s.uconfig
                                                   : nullptr;
        std::map<u32, u32>& writes = op == Pm4::kOpSetShReg        ? s.writes_sh
                                     : op == Pm4::kOpSetContextReg ? s.writes_ctx
                                     : op == Pm4::kOpSetUconfigReg ? s.writes_uconfig
                                                                   : s.writes_config;
        for (u32 k = 1; k < body_words; ++k) {
            const u32 reg = first + k - 1;
            if (space != nullptr && reg < kSpaceSize) {
                space[reg] = body[k];
            }
            if (in_frame) {
                writes[reg] += 1;
            }
        }
        break;
    }
    case Pm4::kOpNop:
        // The "update" form of the shader setters: a context register write inside a no-op.
        if (!compute && body_words >= 2 && (body[0] & 0xFFFF0000u) == Pm4::kMarkContextUpdate) {
            const u32 first = body[0] & 0xFFFF;
            for (u32 k = 1; k < body_words; ++k) {
                if (first + k - 1 < kSpaceSize) {
                    s.ctx[first + k - 1] = body[k];
                }
            }
        }
        break;
    case Pm4::kOpDrawIndex2:
    case Pm4::kOpDrawIndexAuto:
    case Pm4::kOpDrawIndexOffset2:
    case Pm4::kOpDrawIndirect:
    case Pm4::kOpDrawIndexIndirect:
    case Pm4::kOpDrawIndirectMulti:
    case Pm4::kOpDrawIndexIndirectMulti:
    case Pm4::kOpDrawIndexIndirectCountMulti:
        if (!compute) {
            OnDraw(s, op, body, body_words);
        }
        break;
    case Pm4::kOpDispatchDirect:
    case Pm4::kOpDispatchIndirect:
        if (compute) {
            if (s.frame == s.target_frame) {
                s.compute_queue_dispatches += 1;
            }
        } else {
            const u64 cs = ProgramAddress(s, Pm4::kShComputePgmLo);
            NoteShader(s, "cs", cs);
            if (in_frame) {
                s.dispatches += 1;
                s.compute_shaders[cs] += 1;
                Dispatch d{};
                d.program = cs;
                for (u32 k = 0; k < 3; ++k) {
                    d.threads[k] = op == Pm4::kOpDispatchDirect && body_words > k ? body[k] : 0;
                }
                d.after_pass = s.passes.size();
                d.after_draw = s.draws;
                const Gcn::ProgramInfo* info = nullptr;
                if (!NoteReads(s, cs, &s.sh[0x240], &d.reads, &info)) {
                    d.error = info != nullptr && !info->ok ? info->error : "a descriptor pointer leads nowhere";
                }
                if (info != nullptr) {
                    d.writes_memory = info->writes_memory;
                    d.instructions = info->instructions;
                }
                s.dispatch_list.push_back(std::move(d));
            }
        }
        break;
    default:
        break;
    }
}

void OnFlip() {
    State& s = GetState();
    if (s.frame == s.target_frame) {
        WriteReport(s);
        s.done = true;
    }
    s.frame += 1;
}

} // namespace Gpu::Census
