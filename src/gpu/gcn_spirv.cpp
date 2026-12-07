// SPDX-License-Identifier: GPL-3.0-or-later
#include "gpu/gcn_spirv.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cstdio>
#include <cstring>
#include <map>
#include <set>

#include "core/runtime.h"
#include "gpu/gcn_opcodes.h"
#include "gpu/spirv.h"
#include "kernel/memory.h"

// How a program becomes SPIR-V:
//
// 1. Discovery. Starting at the entry point, instructions are decoded along every path (both
//    sides of a conditional branch). A call to a subroutine whose address sits in a user-data
//    register (the vertex-fetch routine) is followed as a jump, and the subroutine's return as a
//    jump back: the subroutine ends up inside the translation.
// 2. Blocks. The instructions are cut into blocks at branch targets; a block that can only be
//    reached from the end of one other block is joined to it.
// 3. Code. Every register the program touches is a local variable of the SPIR-V function, so an
//    instruction translates on its own: take the operands, compute, keep the result. Inside a
//    block the current value of a register is remembered, so it is loaded once at most and
//    stored once, when the block ends: the graphics driver gets much less to chew on. A program
//    of one block is straight-line code. When every branch goes forward (no loops), the blocks
//    come one after the other in an order where each follows all the blocks that lead to it, and
//    each sits inside an `if` on a flag that says "a branch came here". Only a program with a
//    loop needs the general form: the blocks in a `switch` inside a loop, and a variable that
//    says which block runs next. The graphics driver compiles the plain `if`s many times faster.
//
// The meaning of each instruction follows gcn_interp.cpp, case by case; see there for the facts
// about formats, operand numbers and buffer descriptors. One difference in representation only:
// the interpreter and this translator both model one lane of the GPU's 64, so the lane masks
// (EXEC, VCC) only ever hold 0 or 1.
namespace Gcn {
namespace {

using Spirv::Id;

constexpr u32 kM0 = 124;
constexpr u32 kVcc = 106;
constexpr u32 kExec = 126;
constexpr u32 kExportPosition0 = 12;
constexpr u32 kExportParameter0 = 32;
constexpr size_t kMaxInstructions = 16384;
constexpr u32 kMostTurns = 8192; // blocks a program with a loop may run through (EmitDispatch)
constexpr u32 kMostLoopTurns = 65536; // turns all loops of a program may make together (EmitStructured)
bool g_structured_flow = true;        // SetStructuredFlow
bool g_no_exec_select = false;        // SetNoExecSelect (test only)
bool g_line_flags = false;            // SetLineFlags
bool g_clip_distance = true;          // SetClipDistance
bool g_vertex_stores = true;          // SetVertexStores
u32 g_salt = 0;                       // SetSalt

enum class Format : u8 {
    Unknown, Sopp, Sopc, Sop1, Sopk, Sop2, Smrd, Vop3, Mubuf, Mtbuf, Exp, Mimg, Vintrp, Vop1, Vopc, Vop2,
    Ds,
};

enum class Stage : u8 { Vertex, Pixel, Compute };

struct Inst {
    u64 address = 0;
    u32 w0 = 0, w1 = 0, literal = 0;
    u32 words = 1;
    Format format = Format::Unknown;
    bool fetch = false;
    bool sdwa = false; // VOP1/VOP2/VOPC with operand 249: w1 is its SDWA word (Decode)
};

// The code being translated on this thread, when it is a copy (SetCodeImage).
thread_local const CodeImage* t_code_image = nullptr;

const CodeImage* ImageAt(u64 address, u64 size) {
    for (const CodeImage* image = t_code_image; image != nullptr; image = image->next) {
        if (address >= image->address && size <= image->size && address - image->address <= image->size - size) {
            return image;
        }
    }
    return nullptr;
}

bool Readable(u64 address, u64 size) {
    if (t_code_image != nullptr) {
        return ImageAt(address, size) != nullptr;
    }
    return Kernel::Memory::Readable(address, size);
}

bool ReadBytes(u64 address, void* out, u64 size, CodeSnapshot* snapshot = nullptr) {
    if (!Readable(address, size)) {
        if (snapshot != nullptr) {
            snapshot->Remember(address, nullptr, size);
        }
        return false;
    }
    const CodeImage* image = ImageAt(address, size);
    std::memcpy(out,
                image != nullptr ? image->bytes + (address - image->address) : reinterpret_cast<const u8*>(address),
                size);
    if (snapshot != nullptr) {
        snapshot->Remember(address, out, size);
    }
    return true;
}

// The program's name in the game's shader files (ProgramInfo::hash): the first hash of the
// 28-byte description ("OrbShdr") after its code, which the code's second word says is that
// many 8-byte steps away, less one. 0 when there is none.
u32 DescriptionHash(u64 program, CodeSnapshot* snapshot = nullptr) {
    u32 head[2];
    if (!ReadBytes(program, head, sizeof(head), snapshot) || head[1] >= (1u << 20)) {
        return 0;
    }
    u8 description[28];
    if (!ReadBytes(program + (static_cast<u64>(head[1]) + 1) * 8, description, sizeof(description), snapshot) ||
        std::memcmp(description, "OrbShdr", 7) != 0) {
        return 0;
    }
    u32 hash;
    std::memcpy(&hash, description + 16, sizeof(hash));
    return hash;
}

// The caller checks the decoded size. Guest memory must have three readable words.
Inst Decode(u64 address, CodeSnapshot* snapshot) {
    u32 copied[3] = {};
    const u32* p = reinterpret_cast<const u32*>(address);
    if (const CodeImage* image = ImageAt(address, 4)) {
        const u64 at = address - image->address;
        const size_t bytes = std::min<u64>(sizeof(copied), image->size - at);
        std::memcpy(copied, image->bytes + at, bytes);
        if (snapshot != nullptr) {
            snapshot->Remember(address, copied, bytes);
        }
        p = copied;
    } else if (snapshot != nullptr) {
        std::memcpy(copied, p, sizeof(copied));
        snapshot->Remember(address, copied, sizeof(copied));
        p = copied;
    }
    Inst in;
    in.address = address;
    const u32 w = in.w0 = p[0];
    const u32 top6 = w >> 26;
    bool literal = false;
    if ((w >> 23) == 0b101111111) {
        in.format = Format::Sopp;
    } else if ((w >> 23) == 0b101111110) {
        in.format = Format::Sopc;
        literal = (w & 0xFF) == 255 || ((w >> 8) & 0xFF) == 255;
    } else if ((w >> 23) == 0b101111101) {
        in.format = Format::Sop1;
        literal = (w & 0xFF) == 255;
    } else if ((w >> 28) == 0b1011) {
        in.format = Format::Sopk;
    } else if ((w >> 30) == 0b10) {
        in.format = Format::Sop2;
        literal = (w & 0xFF) == 255 || ((w >> 8) & 0xFF) == 255;
    } else if ((w >> 27) == 0b11000) {
        in.format = Format::Smrd;
        // Without an immediate offset, offset 255 is not a scalar register: a 32-bit literal
        // follows, the offset in words (the PS4's GPU generation added it; the game's particle
        // programs use it to reach their curve tables).
        literal = ((w >> 8) & 1) == 0 && (w & 0xFF) == 255;
    } else if (top6 == 0b110100 || top6 == 0b111000 || top6 == 0b111010 || top6 == 0b111110 ||
               top6 == 0b111100) {
        in.format = top6 == 0b110100   ? Format::Vop3
                    : top6 == 0b111000 ? Format::Mubuf
                    : top6 == 0b111010 ? Format::Mtbuf
                    : top6 == 0b111110 ? Format::Exp
                                       : Format::Mimg;
        in.w1 = p[1];
        in.words = 2;
        if (in.format == Format::Vop3) {
            literal = (in.w1 & 0x1FF) == 255 || ((in.w1 >> 9) & 0x1FF) == 255 ||
                      ((in.w1 >> 18) & 0x1FF) == 255;
        }
    } else if (top6 == 0b110010) {
        in.format = Format::Vintrp;
    } else if (top6 == 0b110110) {
        in.format = Format::Ds; // local data share: only compute programs use it
        in.w1 = p[1];
        in.words = 2;
    } else if ((w >> 25) == 0b0111111) {
        in.format = Format::Vop1;
        literal = (w & 0x1FF) == 255;
    } else if ((w >> 25) == 0b0111110) {
        in.format = Format::Vopc;
        literal = (w & 0x1FF) == 255;
    } else if ((w >> 31) == 0) {
        in.format = Format::Vop2;
        const u32 op = (w >> 25) & 0x3F;
        literal = (w & 0x1FF) == 255 || op == Vop2::kVMadmkF32 || op == Vop2::kVMadakF32;
    }
    // Operand 249 of VOP1, VOP2 and VOPC is not a register or a constant: a second word follows,
    // the SDWA word ("sub-dword addressing", the encoding of AMD's later GCN generations, with the
    // S0/S1 bits of the fifth): it names the real first source and how each source and the result
    // are cut down to a byte or a half (Sdwa). The base PS4's GPU has no such operand; the game's
    // shader packs hold four compute programs that use it (AA2BB7C0, 3CB121FC, 5C5DF01A, 0F8A8FED),
    // PS4 Pro programs the regular console never runs (sceKernelIsNeoMode is 0 here).
    if ((in.format == Format::Vop1 || in.format == Format::Vopc || in.format == Format::Vop2) && (w & 0x1FF) == 249) {
        in.sdwa = true;
        in.w1 = p[1];
        in.words = 2;
        literal = false;
    }
    if (literal) {
        in.literal = p[in.words];
        in.words += 1;
    }
    return in;
}

struct Block {
    enum class End : u8 { Stop, Jump, Branch };
    u64 address = 0;
    std::vector<Inst> insts;
    End end = End::Stop;
    u32 condition = 0; // the branch instruction's number, for End::Branch
    u64 target = 0;    // Jump: where to; Branch: where to when the condition holds
    u64 otherwise = 0; // Branch: where to when it does not
};

// Which of the program's textures and samplers a texture read uses (-1: could not be found).
struct ImageSite {
    s16 texture = -1;
    s16 sampler = -1;
};

struct Program {
    Stage stage = Stage::Vertex;
    u64 start = 0; // the address of its first instruction (compute and pixel programs; gpu_debug_at)
    std::map<u64, ImageSite> sites; // by the texture read's address
    std::map<u64, s16> load_buffers; // by a buffer load's address: its index in resources.read_buffers
    ProgramResources resources;
    std::vector<ImageUse> uses;
    bool writes_memory = false;
    bool uses_global_store = false; // a GDS instruction (the global store)
    u32 attributes = 0;
    std::vector<Block> blocks;
    size_t entry = 0;
    s32 call_register = -1;
    u64 call_target = 0;
    u32 instructions = 0;
    bool writes_exec = false;
    bool reads_memory_words = false;   // needs the word-reading helper
    bool reads_elements = false;       // needs the element-decoding helper
    bool sdwa_encoding = false;        // an instruction has operand 249 (Decode): a PS4 Pro program
    std::string error;
};

std::string Describe(const char* what, const Inst& in) {
    char text[160];
    std::snprintf(text, sizeof(text), "%s (instruction %#010x at %#llx)", what, in.w0, in.address);
    return text;
}

bool IsBufferLoadFormatted(const Inst& in) {
    if (in.format == Format::Mtbuf) {
        return true;
    }
    return in.format == Format::Mubuf && ((in.w0 >> 18) & 0x7F) <= Mubuf::kBufferLoadFormatXyzw;
}

// Which of the scalar registers below 16 an instruction writes (bit n = register n).
u32 LowScalarWrites(const Inst& in) {
    const auto range = [](u32 first, u32 count) {
        u32 mask = 0;
        for (u32 n = first; n < first + count && n < 16; ++n) {
            mask |= 1u << n;
        }
        return mask;
    };
    switch (in.format) {
    case Format::Sop2:
    case Format::Sop1:
    case Format::Sopk: return range((in.w0 >> 16) & 0x7F, 2);
    case Format::Smrd: return range((in.w0 >> 15) & 0x7F, 16);
    case Format::Vop3: return range(in.w0 & 0xFF, 2); // compares write a register pair
    case Format::Vopc: return in.sdwa && ((in.w1 >> 15) & 1) != 0 ? range((in.w1 >> 8) & 0x7F, 2) : 0;
    default: return 0;
    }
}

bool WritesExec(const Inst& in) {
    switch (in.format) {
    case Format::Sop2: return ((in.w0 >> 16) & 0x7E) == kExec;
    case Format::Sopk: return ((in.w0 >> 16) & 0x7E) == kExec;
    case Format::Sop1: {
        const u32 op = (in.w0 >> 8) & 0xFF;
        return ((in.w0 >> 16) & 0x7E) == kExec ||
               (op >= Sop1::kSAndSaveexecB64 && op <= Sop1::kSXnorSaveexecB64);
    }
    case Format::Smrd: return ((in.w0 >> 15) & 0x7F) + 16 > kExec;
    case Format::Vopc: return (((in.w0 >> 17) & 0xFF) & 0x10) != 0;
    case Format::Vop3: {
        const u32 op = (in.w0 >> 17) & 0x1FF;
        return op < 256 && ((op & 0x10) != 0 || ((in.w0 & 0xFF) & 0x7E) == kExec);
    }
    default: return false;
    }
}

// Follows where the words in the scalar registers come from, to learn which memory holds the
// texture and sampler descriptors of every texture read. The registers' origins are carried
// along the program's paths, block by block; where two paths meet with different origins for a
// register, its origin is unknown from there on.
void FindResources(Program* out) {
    struct Origin {
        s16 load = -2; // -2: not known; -1: user-data register `word`; else word of that load
        u16 word = 0;
        bool operator==(const Origin&) const = default;
    };
    using Origins = std::array<Origin, 128>;
    std::vector<ProgramResources::Load> loads;
    const auto load_index = [&](const ProgramResources::Load& load) {
        for (size_t i = 0; i < loads.size(); ++i) {
            if (loads[i].parent == load.parent && loads[i].word == load.word &&
                loads[i].offset == load.offset && loads[i].words == load.words) {
                return static_cast<s16>(i);
            }
        }
        if (loads.size() >= 0x7FFF) {
            return static_cast<s16>(-2);
        }
        loads.push_back(load);
        return static_cast<s16>(loads.size() - 1);
    };
    const auto index_of = [](std::vector<ProgramResources::Ref>& list, ProgramResources::Ref ref, size_t limit) {
        for (size_t i = 0; i < list.size(); ++i) {
            if (list[i].load == ref.load && list[i].word == ref.word && list[i].compare == ref.compare) {
                return static_cast<s16>(i);
            }
        }
        if (list.size() >= limit) {
            return static_cast<s16>(-1);
        }
        list.push_back(ref);
        return static_cast<s16>(list.size() - 1);
    };
    std::map<u64, u8> how_used; // by the texture instruction's address

    // What a block does to the origins.
    const auto run_block = [&](const Block& block, Origins& origin) {
        const auto forget = [&](u32 first, u32 count) {
            for (u32 i = 0; i < count; ++i) {
                origin[(first + i) & 127] = Origin{};
            }
        };
        // `count` registers from `first` on that hold consecutive words of one place.
        const auto run = [&](u32 first, u32 count, ProgramResources::Ref* ref) {
            const Origin start = origin[first & 127];
            if (start.load == -2) {
                return false;
            }
            for (u32 i = 1; i < count; ++i) {
                const Origin o = origin[(first + i) & 127];
                if (o.load != start.load || o.word != start.word + i) {
                    return false;
                }
            }
            *ref = ProgramResources::Ref{start.load, start.word, 0};
            return true;
        };
        for (const Inst& in : block.insts) {
            switch (in.format) {
            case Format::Smrd: {
                const u32 op = (in.w0 >> 22) & 0x1F, d = (in.w0 >> 15) & 0x7F;
                const u32 base_reg = ((in.w0 >> 9) & 0x3F) * 2;
                const bool immediate = ((in.w0 >> 8) & 1) != 0;
                const u32 count = op == Smrd::kSLoadDword || op == Smrd::kSBufferLoadDword       ? 1
                                  : op == Smrd::kSLoadDwordx2 || op == Smrd::kSBufferLoadDwordx2 ? 2
                                  : op == Smrd::kSLoadDwordx4 || op == Smrd::kSBufferLoadDwordx4 ? 4
                                  : op == Smrd::kSLoadDwordx8 || op == Smrd::kSBufferLoadDwordx8 ? 8
                                                                                                 : 16;
                const bool plain = op == Smrd::kSLoadDword || op == Smrd::kSLoadDwordx2 ||
                                   op == Smrd::kSLoadDwordx4 || op == Smrd::kSLoadDwordx8 ||
                                   op == Smrd::kSLoadDwordx16;
                const bool through_descriptor = op == Smrd::kSBufferLoadDword || op == Smrd::kSBufferLoadDwordx2 ||
                                                op == Smrd::kSBufferLoadDwordx4 || op == Smrd::kSBufferLoadDwordx8 ||
                                                op == Smrd::kSBufferLoadDwordx16;
                ProgramResources::Ref base;
                s16 index = -2;
                const bool literal_offset = !immediate && (in.w0 & 0xFF) == 255; // Decode
                if (plain && (immediate || literal_offset) && run(base_reg, 2, &base)) {
                    const u32 bytes = immediate ? 4 * (in.w0 & 0xFF) : 4 * in.literal;
                    index = load_index(ProgramResources::Load{base.load, base.word, bytes, count});
                }
                if (plain && index < 0) {
                    out->resources.read_unknown = true; // a pointer that was computed, or a register offset
                }
                if (through_descriptor) { // the whole buffer counts as read: its offset may be in a register
                    ProgramResources::Ref ref;
                    if (!run(base_reg, 4, &ref) || index_of(out->resources.scalar_buffers, ref, 64) < 0) {
                        out->resources.read_unknown = true;
                    }
                }
                if (index >= 0) {
                    for (u32 i = 0; i < count; ++i) {
                        origin[(d + i) & 127] = Origin{index, static_cast<u16>(i)};
                    }
                } else {
                    forget(d, count);
                }
                break;
            }
            case Format::Sop1: {
                const u32 op = (in.w0 >> 8) & 0xFF, d = (in.w0 >> 16) & 0x7F, a = in.w0 & 0xFF;
                if (op == Sop1::kSMovB32 && a <= 127) {
                    origin[d] = origin[a];
                } else if (op == Sop1::kSMovB64 && a <= 126) {
                    const Origin low = origin[a], high = origin[a + 1];
                    origin[d] = low;
                    origin[(d + 1) & 127] = high;
                } else {
                    forget(d, 2);
                }
                break;
            }
            case Format::Sop2: {
                const u32 op = (in.w0 >> 23) & 0x7F;
                const bool one_word = op == Sop2::kSAddU32 || op == Sop2::kSSubU32 || op == Sop2::kSAddI32 ||
                                      op == Sop2::kSAddcU32 || op == Sop2::kSSubbU32 ||
                                      op == Sop2::kSSubI32 || op == Sop2::kSMinI32 || op == Sop2::kSMinU32 ||
                                      op == Sop2::kSMaxI32 || op == Sop2::kSMaxU32 || op == Sop2::kSCselectB32 ||
                                      op == Sop2::kSAndB32 || op == Sop2::kSOrB32 || op == Sop2::kSXorB32 ||
                                      op == Sop2::kSAndn2B32 || op == Sop2::kSOrn2B32 || op == Sop2::kSLshlB32 ||
                                      op == Sop2::kSLshrB32 || op == Sop2::kSAshrI32 || op == Sop2::kSBfmB32 ||
                                      op == Sop2::kSMulI32 || op == Sop2::kSBfeU32;
                forget((in.w0 >> 16) & 0x7F, one_word ? 1 : 2);
                break;
            }
            case Format::Sopk: forget((in.w0 >> 16) & 0x7F, 1); break;
            case Format::Vop1:
                if (((in.w0 >> 9) & 0xFF) == Vop1::kVReadfirstlaneB32) {
                    forget((in.w0 >> 17) & 0x7F, 1);
                }
                break;
            case Format::Vop2: { // the vector instructions that write a scalar register (review of 21/11/2026)
                const u32 op = (in.w0 >> 25) & 0x3F;
                if (op == Vop2::kVReadlaneB32) {
                    forget((in.w0 >> 17) & 0x7F, 1);
                } else if (op >= Vop2::kVAddI32 && op <= Vop2::kVSubbrevU32) {
                    forget(106, 2); // the carry goes to VCC
                }
                break;
            }
            case Format::Vopc: // compares write VCC, or with SDWA the pair its word names
                forget(in.sdwa && ((in.w1 >> 15) & 1) != 0 ? (in.w1 >> 8) & 0x7F : 106, 2);
                break;
            case Format::Vop3: {
                const u32 op = (in.w0 >> 17) & 0x1FF;
                if (op < 256) { // compares: a pair of scalar registers
                    forget(in.w0 & 0x7F, 2);
                } else if (op == 256 + Vop2::kVReadlaneB32 || op == 384 + Vop1::kVReadfirstlaneB32) {
                    forget(in.w0 & 0x7F, 1); // the long forms of the two above
                } else if ((op >= 256 + Vop2::kVAddI32 && op <= 256 + Vop2::kVSubbrevU32) ||
                           op == Vop3::kVDivScaleF32 || op == Vop3::kVDivScaleF64 || op == Vop3::kVMadU64U32 ||
                           op == Vop3::kVMadI64I32) {
                    forget((in.w0 >> 8) & 0x7F, 2); // the long forms that write a carry (or scale) mask to a pair
                }
                break;
            }
            case Format::Mimg: {
                ImageSite site;
                ProgramResources::Ref ref;
                if (run(((in.w1 >> 16) & 0x1F) * 4, 8, &ref)) {
                    site.texture = index_of(out->resources.textures, ref, kMaxProgramTextures);
                }
                const u32 op = (in.w0 >> 18) & 0x7F;
                if (op >= Mimg::kImageSample && run(((in.w1 >> 21) & 0x1F) * 4, 4, &ref)) {
                    // Operations 32..95 come in groups of sixteen whose upper half compares.
                    ref.compare = op < Mimg::kImageGetLod && ((op - Mimg::kImageSample) & 8) != 0 ? 1 : 0;
                    site.sampler = index_of(out->resources.samplers, ref, kMaxProgramSamplers);
                }
                out->sites[in.address] = site;
                how_used[in.address] =
                    op <= Mimg::kImageLoadMipPckSgn                                ? kUseLoad
                    : op >= Mimg::kImageStore && op <= Mimg::kImageStoreMipPck   ? kUseStore
                    : op >= Mimg::kImageGather4 && op <= Mimg::kImageGather4CLzO ? kUseGather
                    : op < Mimg::kImageSample || op == Mimg::kImageGetLod        ? kUseOther
                    : ((op >= Mimg::kImageSampleC && op <= Mimg::kImageSampleCLz) ||
                       (op >= Mimg::kImageSampleCO && op <= Mimg::kImageSampleCLzO) ||
                       op == Mimg::kImageSampleCCd || op == Mimg::kImageSampleCCdCl ||
                       op == Mimg::kImageSampleCCdO || op == Mimg::kImageSampleCCdClO)
                        ? kUseCompare
                        : kUseSample;
                break;
            }
            case Format::Mubuf:
            case Format::Mtbuf: {
                const u32 op = in.format == Format::Mtbuf ? (in.w0 >> 16) & 7 : (in.w0 >> 18) & 0x7F;
                if ((op >= 4 && op <= 7) || (in.format == Format::Mubuf && op >= Mubuf::kBufferStoreByte)) {
                    out->writes_memory = true;
                    ProgramResources::Ref ref;
                    if (!run(((in.w1 >> 16) & 0x1F) * 4, 4, &ref) ||
                        index_of(out->resources.written_buffers, ref, 64) < 0) {
                        out->resources.written_unknown = true;
                        out->resources.read_unknown = true;
                    }
                } else {
                    ProgramResources::Ref ref;
                    s16 index = -1;
                    if (run(((in.w1 >> 16) & 0x1F) * 4, 4, &ref)) {
                        index = index_of(out->resources.read_buffers, ref, 64);
                        if (index >= 0) {
                            out->load_buffers[in.address] = index;
                        }
                    }
                    if (index < 0) {
                        out->resources.read_unknown = true;
                    }
                }
                break;
            }
            case Format::Vintrp:
                if (((in.w0 >> 10) & 0x3F) < 32) {
                    out->attributes |= 1u << ((in.w0 >> 10) & 0x3F);
                }
                break;
            case Format::Ds:
                if (((in.w0 >> 17) & 1) != 0) { // the GDS bit: the global store, not the local share
                    out->uses_global_store = true;
                }
                break;
            default: break;
            }
        }
    };

    std::map<u64, size_t> block_at;
    for (size_t i = 0; i < out->blocks.size(); ++i) {
        block_at[out->blocks[i].address] = i;
    }
    std::vector<Origins> arriving(out->blocks.size());
    std::vector<bool> reached(out->blocks.size(), false);
    for (u16 n = 0; n < 16; ++n) {
        arriving[out->entry][n] = Origin{-1, n};
    }
    reached[out->entry] = true;
    std::vector<size_t> work{out->entry};
    while (!work.empty()) {
        const size_t at = work.back();
        work.pop_back();
        const Block& block = out->blocks[at];
        Origins origin = arriving[at];
        run_block(block, origin);
        const u64 next[2] = {block.target, block.otherwise};
        const u32 ways = block.end == Block::End::Stop ? 0 : block.end == Block::End::Jump ? 1 : 2;
        for (u32 k = 0; k < ways; ++k) {
            const auto found = block_at.find(next[k]);
            if (found == block_at.end()) {
                continue;
            }
            const size_t to = found->second;
            if (!reached[to]) {
                reached[to] = true;
                arriving[to] = origin;
                work.push_back(to);
                continue;
            }
            bool changed = false;
            for (u32 n = 0; n < 128; ++n) {
                if (arriving[to][n].load != -2 && !(arriving[to][n] == origin[n])) {
                    arriving[to][n] = Origin{};
                    changed = true;
                }
            }
            if (changed) {
                work.push_back(to);
            }
        }
    }
    for (const auto& [address, site] : out->sites) {
        bool noted = false;
        for (ImageUse& use : out->uses) {
            if (use.texture == site.texture) {
                use.how |= how_used[address];
                noted = true;
            }
        }
        if (!noted) {
            out->uses.push_back(ImageUse{site.texture, how_used[address]});
        }
    }
    // Every followed load is kept: what it reads has to be current in the card's copy of the
    // memory (ReadPlaces), whether it leads to a descriptor or not. Until 21/11/2026 only the loads
    // that lead to a descriptor were kept. A load's parent always comes before it.
    out->resources.loads = std::move(loads);
}

bool Discover(u64 entry, const u32 user_data[16], Program* out, bool bounded = false,
              CodeSnapshot* snapshot = nullptr) {
    struct End {
        Block::End kind;
        u32 condition;
        u64 target, otherwise;
    };
    std::map<u64, Inst> insts;
    std::map<u64, End> ends;
    std::set<u64> leaders{entry};
    std::vector<std::pair<u64, bool>> work{{entry, false}};
    u64 return_address = 0;
    u32 link_register = 0;
    u32 low_written = 0;
    bool first_run = true;

    while (!work.empty()) {
        auto [at, fetch] = work.back();
        work.pop_back();
        while (insts.count(at) == 0) {
            if (insts.size() >= kMaxInstructions) {
                out->error = "the program is too long";
                return false;
            }
            constexpr size_t kDecodeBytes = 12;
            const size_t readable_bytes = t_code_image != nullptr ? 4 : kDecodeBytes;
            if (!Readable(at, readable_bytes)) {
                if (snapshot != nullptr) {
                    snapshot->Remember(at, nullptr, readable_bytes);
                }
                char text[96];
                std::snprintf(text, sizeof(text), "the program runs into unmapped memory at %#llx", at);
                out->error = text;
                return false;
            }
            Inst in = Decode(at, snapshot);
            in.fetch = fetch;
            if (t_code_image != nullptr && !Readable(at, 4ull * in.words)) {
                if (snapshot != nullptr) {
                    snapshot->Remember(at, nullptr, 4ull * in.words);
                }
                out->error = "instruction extends past its code span";
                return false;
            }
            if (in.format == Format::Unknown) {
                out->error = Describe("instruction format not translated", in);
                return false;
            }
            insts.emplace(at, in);
            const u64 next = at + 4ull * in.words;
            const CodeImage* const span = bounded ? ImageAt(at, 4) : nullptr;
            const auto within_span = [&](u64 target) {
                return !bounded || (ImageAt(target, 4) == span && (target & 3) == 0);
            };
            out->writes_exec = out->writes_exec || WritesExec(in);
            if (in.format == Format::Mubuf || in.format == Format::Mtbuf) {
                out->reads_memory_words = true;
                out->reads_elements = out->reads_elements || IsBufferLoadFormatted(in);
            }

            if (in.format == Format::Sopp) {
                const u32 op = (in.w0 >> 16) & 0x7F;
                const u64 target = at + 4 + 4 * static_cast<s64>(static_cast<s16>(in.w0 & 0xFFFF));
                if (op == Sopp::kSEndpgm) {
                    ends[at] = End{Block::End::Stop, 0, 0, 0};
                    break;
                }
                if (op == Sopp::kSBranch) {
                    if (!within_span(target)) {
                        return false;
                    }
                    ends[at] = End{Block::End::Jump, 0, target, 0};
                    leaders.insert(target);
                    work.emplace_back(target, fetch);
                    break;
                }
                if (op == Sopp::kSCbranchScc0 || op == Sopp::kSCbranchScc1 ||
                    op == Sopp::kSCbranchVccz || op == Sopp::kSCbranchVccnz ||
                    op == Sopp::kSCbranchExecz || op == Sopp::kSCbranchExecnz) {
                    if (!within_span(target)) {
                        return false;
                    }
                    ends[at] = End{Block::End::Branch, op, target, next};
                    leaders.insert(target);
                    leaders.insert(next);
                    work.emplace_back(target, fetch);
                } else if (op != Sopp::kSNop && op != Sopp::kSWaitcnt && op != Sopp::kSBarrier &&
                           (op < 13 || op > 22 || op == 18)) {
                    // 13..22 but 18 (trap) only talk to the GPU's scheduler and debugger: halt,
                    // sleep, priority, messages, cache, performance level, trace data.
                    out->error = Describe("program-flow instruction not translated", in);
                    return false;
                }
            } else if (in.format == Format::Sop1 && (((in.w0 >> 8) & 0xFF) == Sop1::kSSwappcB64 ||
                                                     ((in.w0 >> 8) & 0xFF) == Sop1::kSSetpcB64)) {
                const bool swap = ((in.w0 >> 8) & 0xFF) == Sop1::kSSwappcB64;
                const u32 source = in.w0 & 0xFF, destination = (in.w0 >> 16) & 0x7F;
                if (swap && user_data != nullptr && out->call_register < 0 && first_run && source < 15 &&
                    (low_written & (3u << source)) == 0) {
                    // A call through a user-data register pair that still holds what the game
                    // put there: the address is known now.
                    out->call_register = static_cast<s32>(source);
                    out->call_target =
                        user_data[source] | (static_cast<u64>(user_data[source + 1]) << 32);
                    return_address = next;
                    link_register = destination;
                    ends[at] = End{Block::End::Jump, 0, out->call_target, 0};
                    leaders.insert(out->call_target);
                    work.emplace_back(out->call_target, true);
                } else if (out->call_register >= 0 && source == link_register) {
                    if (bounded && (swap || span == t_code_image)) {
                        return false;
                    }
                    ends[at] = End{Block::End::Jump, 0, return_address, 0};
                    leaders.insert(return_address);
                    work.emplace_back(return_address, false);
                } else {
                    out->error = Describe("jump to an address computed at run time", in);
                    return false;
                }
                break;
            }
            if (!within_span(next)) {
                return false;
            }
            if (first_run) {
                low_written |= LowScalarWrites(in);
            }
            at = next;
        }
        first_run = false;
    }

    // Keep the main program and fetch routine in the same order at every placement.
    std::vector<const Inst*> ordered;
    ordered.reserve(insts.size());
    for (const bool fetch : {false, true}) {
        for (const auto& [address, in] : insts) {
            if (in.fetch == fetch) {
                ordered.push_back(&in);
            }
        }
    }
    // Cut into blocks in address order within each span.
    const Inst* previous = nullptr;
    for (const Inst* instruction : ordered) {
        const Inst& in = *instruction;
        const u64 address = in.address;
        const bool contiguous =
            previous != nullptr && previous->fetch == in.fetch && previous->address + 4ull * previous->words == address;
        if (out->blocks.empty() || leaders.count(address) != 0 || !contiguous ||
            ends.count(previous->address) != 0) {
            if (!out->blocks.empty() && ends.count(previous->address) == 0) {
                // The block before simply runs on into this one.
                out->blocks.back().end = Block::End::Jump;
                out->blocks.back().target = address;
            }
            out->blocks.emplace_back().address = address;
        }
        Block& block = out->blocks.back();
        const auto end = ends.find(address);
        if (end != ends.end()) {
            block.end = end->second.kind;
            block.condition = end->second.condition;
            block.target = end->second.target;
            block.otherwise = end->second.otherwise;
        }
        // Program-flow instructions carry no data; the barrier of compute programs is kept.
        if (in.format != Format::Sopp ||
            (out->stage == Stage::Compute && ((in.w0 >> 16) & 0x7F) == Sopp::kSBarrier)) {
            block.insts.push_back(in);
        }
        out->sdwa_encoding = out->sdwa_encoding || in.sdwa;
        previous = instruction;
    }
    out->instructions = static_cast<u32>(insts.size());

    // Join a block to the only block that leads to it.
    for (bool changed = true; changed;) {
        changed = false;
        std::map<u64, u32> arrivals;
        for (const Block& block : out->blocks) {
            if (block.end != Block::End::Stop) {
                ++arrivals[block.target];
            }
            if (block.end == Block::End::Branch) {
                ++arrivals[block.otherwise];
            }
        }
        for (size_t i = 0; i < out->blocks.size() && !changed; ++i) {
            Block& block = out->blocks[i];
            if (block.end != Block::End::Jump || block.target == entry ||
                arrivals[block.target] != 1 || block.target == block.address) {
                continue;
            }
            for (size_t j = 0; j < out->blocks.size(); ++j) {
                if (out->blocks[j].address != block.target) {
                    continue;
                }
                const Block next = out->blocks[j];
                block.insts.insert(block.insts.end(), next.insts.begin(), next.insts.end());
                block.end = next.end;
                block.condition = next.condition;
                block.target = next.target;
                block.otherwise = next.otherwise;
                out->blocks.erase(out->blocks.begin() + static_cast<std::ptrdiff_t>(j));
                changed = true;
                break;
            }
        }
    }
    for (size_t i = 0; i < out->blocks.size(); ++i) {
        if (out->blocks[i].address == entry) {
            out->entry = i;
        }
    }
    if (bounded) {
        return true;
    }
    FindResources(out);
    if (out->stage == Stage::Vertex) { // what it does with its textures is of no use there
        out->uses.clear();
    }
    return true;
}

// The packed fetch call writes s[0:1]. A read of either word after the call needs the real
// return PC, except for the statically linked s_setpc_b64. The operand ranges below err on
// the side of keeping the PC. Only unconditional scalar writes kill its words.
bool FetchLinkIsRead(const Program& program) {
    const auto range = [](u32 first, u32 count) {
        u32 mask = 0;
        for (u32 n = first; n < first + count; ++n) {
            const u32 reg = n & 127;
            if (reg < 2) {
                mask |= 1u << reg;
            }
        }
        return mask;
    };
    const auto operand = [&](u32 selector, u32 count) { return selector < 128 ? range(selector, count) : 0; };
    std::map<u64, size_t> indices;
    for (size_t i = 0; i < program.blocks.size(); ++i) {
        indices.emplace(program.blocks[i].address, i);
    }
    std::vector<u32> seen(program.blocks.size());
    std::vector<std::pair<size_t, u32>> work;
    // Start at the call itself. There may be a path back to it from the return.
    for (size_t i = 0; i < program.blocks.size(); ++i) {
        for (const Inst& in : program.blocks[i].insts) {
            if (in.format == Format::Sop1 && ((in.w0 >> 8) & 0xFF) == Sop1::kSSwappcB64) {
                if (((in.w0 >> 16) & 0x7F) != 0) {
                    return true; // other link registers can have implicit uses
                }
                work.emplace_back(i, 0);
            }
        }
    }
    while (!work.empty()) {
        const auto [index, incoming] = work.back();
        work.pop_back();
        u32 live = incoming;
        const Block& block = program.blocks[index];
        for (const Inst& in : block.insts) {
            const u32 w = in.w0, second = in.w1;
            const u32 d = (w >> 16) & 0x7F, a = w & 0xFF, b = (w >> 8) & 0xFF;
            if (in.format == Format::Sop1 && b == Sop1::kSSwappcB64) {
                live = 3;
                continue;
            }
            if (live == 0) {
                continue;
            }
            u32 read = 0, written = 0;
            switch (in.format) {
            case Format::Sop1:
                if (b != Sop1::kSSetpcB64 && b != Sop1::kSGetpcB64) {
                    read = operand(a, b == Sop1::kSMovB32 ? 1 : 2);
                }
                if (b == Sop1::kSMovB32) {
                    written = range(d, 1);
                } else if (b == Sop1::kSMovB64 || b == Sop1::kSGetpcB64) {
                    written = range(d, 2);
                } else if (b == Sop1::kSCmovB32) {
                    read |= range(d, 1);
                }
                break;
            case Format::Sop2:
            case Format::Sopc:
                read = operand(a, 2) | operand(b, 2);
                break;
            case Format::Sopk:
                if (((w >> 23) & 0x1F) == Sopk::kSMovkI32) {
                    written = range(d, 1);
                } else {
                    read = range(d, 1);
                }
                break;
            case Format::Smrd: {
                read = range(((w >> 9) & 0x3F) * 2, 4) | (((w >> 8) & 1) == 0 ? operand(a, 1) : 0);
                const u32 op = (w >> 22) & 0x1F;
                if (op <= Smrd::kSLoadDwordx16 ||
                    (op >= Smrd::kSBufferLoadDword && op <= Smrd::kSBufferLoadDwordx16)) {
                    written = range((w >> 15) & 0x7F, 1u << (op & 7));
                }
                break;
            }
            case Format::Mubuf:
            case Format::Mtbuf:
                read = range(((second >> 16) & 31) * 4, 4) | operand(second >> 24, 1);
                break;
            case Format::Mimg:
                read = range(((second >> 16) & 31) * 4, 8) | range(((second >> 21) & 31) * 4, 4);
                break;
            case Format::Vop1:
            case Format::Vop2:
            case Format::Vopc:
                if (in.sdwa) { // the sources a scalar may hold: the SDWA word's S0 and S1 bits
                    read = (((second >> 23) & 1) != 0 ? operand(second & 0xFF, 2) : 0) |
                           (in.format != Format::Vop1 && ((second >> 31) & 1) != 0 ? operand((w >> 9) & 0xFF, 2) : 0);
                } else {
                    read = operand(w & 511, 2);
                }
                break;
            case Format::Vop3: {
                const u32 op = (w >> 17) & 511;
                const u32 a_v = second & 511, b_v = (second >> 9) & 511, c_v = (second >> 18) & 511;
                // The unused selectors of VOP3's one- and two-operand forms are often zero.
                // v_mac reads its third value from the VGPR destination.
                if (op >= 384) {
                    read = operand(a_v, op == 384 + Vop1::kVMovB32 ? 1 : 2);
                } else if (op == 256 + Vop2::kVMacF32) {
                    read = operand(a_v, 1) | operand(b_v, 1);
                } else {
                    read = operand(a_v, 2) | operand(b_v, 2) | operand(c_v, 2);
                }
                break;
            }
            case Format::Sopp:
            case Format::Ds:
            case Format::Exp:
            case Format::Vintrp:
                break;
            default:
                return true;
            }
            if ((live & read) != 0) {
                return true;
            }
            live &= ~written;
        }
        const auto propagate = [&](u64 target) {
            const auto at = indices.find(target);
            if (at == indices.end()) {
                return false;
            }
            const size_t to = at->second;
            const u32 added = live & ~seen[to];
            if (added != 0) {
                seen[to] |= added;
                work.emplace_back(to, added);
            }
            return true;
        };
        if (live != 0 && block.end != Block::End::Stop) {
            if (!propagate(block.target) || (block.end == Block::End::Branch && !propagate(block.otherwise))) {
                return true;
            }
        }
    }
    return false;
}

class Emitter {
public:
    Emitter(const Program& program, bool capture, const PixelSetup* setup,
            const ComputeSetup* compute = nullptr)
        : p_(program), stage_(program.stage), capture_(capture), setup_(setup), compute_(compute),
          kinds_(setup != nullptr ? setup->texture_kind : compute != nullptr ? compute->texture_kind : nullptr) {}

    // A vertex program's texture kinds (TranslateVertexProgram): without them its reads give zero.
    void SetVertexKinds(const u8* kinds) { kinds_ = kinds; }

    // The stride and format words of the buffers of ProgramResources::read_buffers, to be built in.
    void SetKnownBuffers(const std::vector<BufferWords>* known) {
        known_buffers_ = known != nullptr && known->size() == p_.resources.read_buffers.size() ? known : nullptr;
    }

    bool Run(Translation* out) {
        t_void_ = m.Void();
        t_bool_ = m.Bool();
        t_uint_ = m.Uint();
        t_int_ = m.Int();
        t_float_ = m.Float();
        t_vec2_ = m.Vector(t_float_, 2);
        t_vec4_ = m.Vector(t_float_, 4);
        t_uvec4_ = m.Vector(t_uint_, 4);
        exec_dynamic_ = p_.writes_exec;
        DeclareSurroundings();
        if (p_.reads_memory_words) {
            BuildReadWord();
        }
        if (p_.reads_elements) {
            BuildLoadElement();
        }

        const bool vertex = stage_ == Stage::Vertex, pixel = stage_ == Stage::Pixel;
        const Id main = m.BeginFunction(t_void_);
        // Shows up in SPIR-V tools and graphics debuggers. The program's name, not its address:
        // the game loads the same program at several places, and the driver makes a pipeline it
        // has seen (its disk cache) only when the SPIR-V is the same to the byte.
        char name[40];
        std::snprintf(name, sizeof(name), "%s_%08X", vertex ? "vs" : pixel ? "ps" : "cs",
                      DescriptionHash(p_.blocks[p_.entry].address));
        m.Name(main, name);
        if (g_salt != 0) {
            Cu(0x5A170000u ^ g_salt); // SetSalt: test runs
        }
        if (vertex) {
            for (u32 i = 0; i < 4; ++i) {
                position_[i] = m.Local(t_uint_, Cu(i == 3 ? std::bit_cast<u32>(1.0f) : 0));
            }
        }
        if (p_.blocks.size() == 1) {
            EmitBlock(p_.blocks[0]);
        } else if (g_structured_flow ? !EmitStructured() : !EmitGuarded()) {
            EmitDispatch();
        }
        BeginBlockValues();
        if (vertex) {
            WriteVertexOutputs();
        } else if (pixel) {
            WritePixelOutputs();
        }
        m.Do(spv::OpReturn, {});
        WritePrologue();
        m.EndFunction();
        m.EntryPoint(vertex  ? spv::ExecutionModelVertex
                     : pixel ? spv::ExecutionModelFragment
                             : spv::ExecutionModelGLCompute,
                     main, "main");
        if (stage_ == Stage::Compute) {
            m.ExecutionMode(main, spv::ExecutionModeLocalSize,
                            {compute_->threads[0], compute_->threads[1], compute_->threads[2]});
        }
        if (pixel) {
            m.ExecutionMode(main, spv::ExecutionModeOriginUpperLeft);
            if (depth_ != 0) {
                m.ExecutionMode(main, spv::ExecutionModeDepthReplacing);
            } else if (setup_ != nullptr && setup_->early_tests != 0 && !setup_->pixel_stores) {
                // A lane that is off at the export still drops its colours (WritePixelOutputs);
                // depth and stencil are settled before the program, as on the PS4 for such a draw.
                m.ExecutionMode(main, spv::ExecutionModeEarlyFragmentTests);
            }
            m.Capability(spv::CapabilityDerivativeControl);
        }
        if (capture_) {
            m.Capability(spv::CapabilityTransformFeedback);
            m.ExecutionMode(main, spv::ExecutionModeXfb);
        }
        if (!error_.empty()) {
            out->error = error_;
            return false;
        }
        out->spirv = m.Assemble();
        out->parameters = parameters_;
        out->targets = targets_;
        out->reads_textures = reads_textures_;
        out->stores_formatted = stores_formatted_;
        out->stored = stored_;
        out->flow_fallback = flow_note_;
        out->uses_address = uses_address_;
        return true;
    }

private:
    // ---- the module around the code -----------------------------------------------------------

    void DeclareSurroundings() {
        // The game's memory: struct { uint words[]; }.
        const Id words = m.RuntimeArray(t_uint_);
        m.Decorate(words, spv::DecorationArrayStride, {4});
        const Id memory_type = m.Struct({words});
        m.Decorate(memory_type, spv::DecorationBlock);
        m.MemberDecorate(memory_type, 0, spv::DecorationOffset, {0});
        // A vertex program that writes memory (EmitBufferStore) needs it writable: without the
        // card's vertexPipelineStoresAndAtomics, Vulkan wants every storage buffer a vertex program
        // uses marked as not written.
        const bool vertex_writes = stage_ == Stage::Vertex && p_.writes_memory && g_vertex_stores && !capture_;
        if (stage_ != Stage::Compute && !vertex_writes) {
            m.MemberDecorate(memory_type, 0, spv::DecorationNonWritable);
        }
        memory_type_ = memory_type;
        memory_ = m.Global(memory_type, spv::StorageClassStorageBuffer);
        m.Decorate(memory_, spv::DecorationDescriptorSet, {0});
        m.Decorate(memory_, spv::DecorationBinding, {0});
        memory_word_pointer_ = m.Pointer(spv::StorageClassStorageBuffer, t_uint_);

        // ShaderConstants.
        const Id sixteen_words = m.Array(t_uint_, 16);
        m.Decorate(sixteen_words, spv::DecorationArrayStride, {4});
        const Id four_words = m.Array(t_uint_, 4);
        m.Decorate(four_words, spv::DecorationArrayStride, {4});
        const Id constants_type = m.Struct(
            {sixteen_words, t_uint_, t_uint_, sixteen_words, sixteen_words, four_words, four_words, four_words});
        m.Decorate(constants_type, spv::DecorationBlock);
        m.MemberDecorate(constants_type, 0, spv::DecorationOffset, {0});
        m.MemberDecorate(constants_type, 1, spv::DecorationOffset, {64});
        m.MemberDecorate(constants_type, 2, spv::DecorationOffset, {68});
        m.MemberDecorate(constants_type, 3, spv::DecorationOffset, {72});
        m.MemberDecorate(constants_type, 4, spv::DecorationOffset, {136});
        m.MemberDecorate(constants_type, 5, spv::DecorationOffset, {200});
        m.MemberDecorate(constants_type, 6, spv::DecorationOffset, {216});
        m.MemberDecorate(constants_type, 7, spv::DecorationOffset, {232}); // the user clip plane
        constants_ = m.Global(constants_type, spv::StorageClassPushConstant);
        constant_pointer_ = m.Pointer(spv::StorageClassPushConstant, t_uint_);

        if (stage_ == Stage::Vertex) {
            position_out_ = m.Global(t_vec4_, spv::StorageClassOutput);
            m.Decorate(position_out_, spv::DecorationBuiltIn, {spv::BuiltInPosition});
            if (g_clip_distance) {
                m.Capability(spv::CapabilityClipDistance);
                clip_out_ = m.Global(m.Array(t_float_, 1), spv::StorageClassOutput);
                m.Decorate(clip_out_, spv::DecorationBuiltIn, {spv::BuiltInClipDistance});
            }
            if (capture_) {
                m.Decorate(position_out_, spv::DecorationXfbBuffer, {0});
                m.Decorate(position_out_, spv::DecorationXfbStride, {16});
                m.Decorate(position_out_, spv::DecorationOffset, {0});
            }
        }
        if (kinds_ != nullptr && !p_.resources.textures.empty()) {
            // texture2DArray textures[kTextureSlots]; sampler samplers[kSamplerSlots];
            image_type_ = m.Type(spv::OpTypeImage,
                                 {t_float_, spv::Dim2D, 0, 1, 0, 1, spv::ImageFormatUnknown});
            sampler_type_ = m.Type(spv::OpTypeSampler, {});
            sampled_image_type_ = m.Type(spv::OpTypeSampledImage, {image_type_});
            textures_ = m.Global(m.Array(image_type_, kTextureSlots), spv::StorageClassUniformConstant);
            m.Decorate(textures_, spv::DecorationDescriptorSet, {1});
            m.Decorate(textures_, spv::DecorationBinding, {0});
            samplers_ = m.Global(m.Array(sampler_type_, kSamplerSlots), spv::StorageClassUniformConstant);
            m.Decorate(samplers_, spv::DecorationDescriptorSet, {1});
            m.Decorate(samplers_, spv::DecorationBinding, {1});
            bool integers = false, volumes = false;
            for (size_t i = 0; i < p_.resources.textures.size() && i < kMaxProgramTextures; ++i) {
                integers = integers || kinds_[i] == kTextureUint;
                volumes = volumes || kinds_[i] == kTexture3D;
            }
            if (volumes) {
                volume_image_type_ = m.Type(spv::OpTypeImage,
                                            {t_float_, spv::Dim3D, 0, 0, 0, 1, spv::ImageFormatUnknown});
                volume_sampled_type_ = m.Type(spv::OpTypeSampledImage, {volume_image_type_});
                volume_textures_ = m.Global(m.Array(volume_image_type_, kVolumeTextureSlots),
                                            spv::StorageClassUniformConstant);
                m.Decorate(volume_textures_, spv::DecorationDescriptorSet, {1});
                m.Decorate(volume_textures_, spv::DecorationBinding, {3});
            }
            if (integers) {
                integer_image_type_ = m.Type(spv::OpTypeImage,
                                             {t_uint_, spv::Dim2D, 0, 1, 0, 1, spv::ImageFormatUnknown});
                integer_textures_ = m.Global(m.Array(integer_image_type_, kIntegerTextureSlots),
                                             spv::StorageClassUniformConstant);
                m.Decorate(integer_textures_, spv::DecorationDescriptorSet, {1});
                m.Decorate(integer_textures_, spv::DecorationBinding, {2});
            }
        }
    }

    Id Constant(u32 member) {
        return m.Load(t_uint_, m.Op(spv::OpAccessChain, constant_pointer_, {constants_, Cu(member)}));
    }

    // One word of the game's memory by its index in the array.
    Id MemoryPointer(Id index) {
        const Id clamped = m.Ext(GLSLstd450UMin, t_uint_, {index, Constant(2)});
        return m.Op(spv::OpAccessChain, memory_word_pointer_, {memory_, Cu(0), clamped});
    }
    Id Memory(Id index) { return m.Load(t_uint_, MemoryPointer(index)); }
    // The same word in the game's own pages (set 0, binding 2). Programs read and write the
    // card's copy of the memory (binding 0). For the game to see what they wrote, the renderer
    // copies the buffers a program writes back to the game's pages after it ran; only a program
    // that writes through a descriptor whose place the analysis could not follow
    // (ProgramResources::written_unknown) writes every word to the game's pages itself, which is
    // slow: each such write crosses the bus.
    // Notes that the word with this index of the card's copy of the memory was written: one flag
    // word per kWrittenPieceWords words (set 0, binding 3). The renderer copies the flagged
    // pieces back to the game's pages.
    void FlagWritten(Id index) {
        if (written_flags_ == 0) {
            written_flags_ = m.Global(memory_type_, spv::StorageClassStorageBuffer);
            m.Decorate(written_flags_, spv::DecorationDescriptorSet, {0});
            m.Decorate(written_flags_, spv::DecorationBinding, {3});
        }
        const Id clamped = m.Ext(GLSLstd450UMin, t_uint_, {index, Constant(2)});
        const Id piece = Shr(clamped, Cu(std::countr_zero(kWrittenPieceWords)));
        const Id flag = m.Op(spv::OpAccessChain, memory_word_pointer_, {written_flags_, Cu(0), piece});
        if (stage_ == Stage::Pixel) {
            Atomic(spv::OpAtomicOr, flag, Cu(1));
            if (g_line_flags) {
                // Four 8-bit line flags occupy one word. Atomically set the selected byte.
                if (written_lines_ == 0) {
                    written_lines_ = m.Global(memory_type_, spv::StorageClassStorageBuffer);
                    m.Decorate(written_lines_, spv::DecorationDescriptorSet, {0});
                    m.Decorate(written_lines_, spv::DecorationBinding, {4});
                }
                const Id line = Shr(clamped, Cu(std::countr_zero(kWrittenLineWords)));
                const Id word = m.Op(spv::OpAccessChain, memory_word_pointer_, {written_lines_, Cu(0), Shr(line, Cu(2))});
                Atomic(spv::OpAtomicOr, word, Shl(Cu(1), Shl(And(line, Cu(3)), Cu(3))));
            }
            return;
        }
        m.Store(flag, Cu(1));
        if (!g_line_flags) {
            return;
        }
        // And the line's byte (a plain store: no atomic needed, many threads store the same 1):
        // the copy back takes only the lines written, not the bytes the game may have written
        // next to them meanwhile.
        if (written_lines_ == 0) {
            m.Capability(spv::CapabilityInt8);
            m.Capability(spv::CapabilityStorageBuffer8BitAccess);
            t_byte_ = m.Type(spv::OpTypeInt, {8, 0});
            const Id bytes = m.RuntimeArray(t_byte_);
            m.Decorate(bytes, spv::DecorationArrayStride, {1});
            const Id block = m.Struct({bytes});
            m.Decorate(block, spv::DecorationBlock);
            m.MemberDecorate(block, 0, spv::DecorationOffset, {0});
            written_lines_ = m.Global(block, spv::StorageClassStorageBuffer);
            m.Decorate(written_lines_, spv::DecorationDescriptorSet, {0});
            m.Decorate(written_lines_, spv::DecorationBinding, {4});
            byte_pointer_ = m.Pointer(spv::StorageClassStorageBuffer, t_byte_);
        }
        const Id line = Shr(clamped, Cu(std::countr_zero(kWrittenLineWords)));
        m.Store(m.Op(spv::OpAccessChain, byte_pointer_, {written_lines_, Cu(0), line}), m.Const(t_byte_, 1));
    }
    Id HostPointer(Id index) {
        if (host_memory_ == 0) {
            host_memory_ = m.Global(memory_type_, spv::StorageClassStorageBuffer);
            m.Decorate(host_memory_, spv::DecorationDescriptorSet, {0});
            m.Decorate(host_memory_, spv::DecorationBinding, {2});
        }
        const Id clamped = m.Ext(GLSLstd450UMin, t_uint_, {index, Constant(2)});
        return m.Op(spv::OpAccessChain, memory_word_pointer_, {host_memory_, Cu(0), clamped});
    }
    // An address (its low 32 bits) as a byte offset into the array.
    Id Relative(Id address) { return Sub(address, Constant(1)); }

    // uint ReadWord(uint offset): the 32 bits at any byte offset of the array.
    void BuildReadWord() {
        std::vector<Id> parameters;
        read_word_ = m.BeginFunction(t_uint_, {t_uint_}, &parameters);
        const Id offset = parameters[0];
        const Id index = Shr(offset, Cu(2));
        const Id shift = Shl(And(offset, Cu(3)), Cu(3));
        const Id first = Memory(index);
        const Id second = Memory(Add(index, Cu(1)));
        const Id joined = Or(Shr(first, shift), Shl(second, And(Sub(Cu(32), shift), Cu(31))));
        m.Do(spv::OpReturnValue, {Sel(Cmp(spv::OpIEqual, shift, Cu(0)), first, joined)});
        m.EndFunction();
    }

    // uvec4 LoadElement(uint offset, uint data_format, uint number_format): one element of a
    // buffer as four 32-bit values, like ReadElement in the interpreter.
    void BuildLoadElement() {
        std::vector<Id> parameters;
        load_element_ = m.BeginFunction(t_uvec4_, {t_uint_, t_uint_, t_uint_}, &parameters);
        const Id offset = parameters[0], data_format = parameters[1], number_format = parameters[2];
        Id word[4];
        for (u32 i = 0; i < 4; ++i) {
            word[i] = m.Op(spv::OpFunctionCall, t_uint_, {read_word_, Add(offset, Cu(4 * i))});
        }
        // Per data format, four bits each: how many components, and their width (1 = 8 bits,
        // 2 = 16, 3 = 32, 4 = the two packed 10-10-10-2 layouts).
        const Id nibble = Shl(And(data_format, Cu(7)), Cu(2));
        const Id low_half = Cmp(spv::OpULessThan, data_format, Cu(8));
        const Id components =
            And(Shr(Sel(low_half, Cu(0x00212110), Cu(0x04342444)), nibble), Cu(0xF));
        const Id width = And(Shr(Sel(low_half, Cu(0x00231210), Cu(0x03323144)), nibble), Cu(0xF));
        const Id is8 = Cmp(spv::OpIEqual, width, Cu(1));
        const Id is16 = Cmp(spv::OpIEqual, width, Cu(2));
        const Id is32 = Cmp(spv::OpIEqual, width, Cu(3));
        // The two packed formats are named from the high bits down: 9, "2-10-10-10", has x in
        // the low ten bits and w in the top two; 8, "10-10-10-2", is the other way round.
        const Id x_in_low_bits = Cmp(spv::OpIEqual, data_format, Cu(9));
        const auto format_is = [&](u32 n) { return Cmp(spv::OpIEqual, number_format, Cu(n)); };
        const Id integer = m.Op(spv::OpLogicalOr, t_bool_, {format_is(4), format_is(5)});
        const Id one = Sel(integer, Cu(1), Cu(std::bit_cast<u32>(1.0f)));
        const Id t_vec2 = m.Vector(t_float_, 2);
        Id out[4];
        for (u32 i = 0; i < 4; ++i) {
            const Id raw8 = And(Shr(word[0], Cu(8 * i)), Cu(0xFF));
            const Id raw16 = And(Shr(word[i / 2], Cu(16 * (i & 1))), Cu(0xFFFF));
            const Id packed_x_low =
                i == 3 ? Shr(word[0], Cu(30)) : And(Shr(word[0], Cu(10 * i)), Cu(0x3FF));
            const Id packed_w_low =
                i == 3 ? And(word[0], Cu(3)) : And(Shr(word[0], Cu(22 - 10 * i)), Cu(0x3FF));
            const Id raw = Sel(is8, raw8, Sel(is16, raw16, Sel(is32, word[i],
                               Sel(x_in_low_bits, packed_x_low, packed_w_low))));
            const Id bits = Sel(is8, Cu(8), Sel(is16, Cu(16), Sel(is32, Cu(32), Cu(i == 3 ? 2 : 10))));
            const Id spare = Sub(Cu(32), bits);
            const Id as_signed = Sar(Shl(raw, spare), spare);
            const Id maximum = Shr(Cu(0xFFFFFFFFu), spare);
            const Id raw_float = m.Op(spv::OpConvertUToF, t_float_, {raw});
            const Id signed_float = m.Op(spv::OpConvertSToF, t_float_, {AsI(as_signed)});
            const Id unorm =
                FBin(spv::OpFDiv, raw_float, m.Op(spv::OpConvertUToF, t_float_, {maximum}));
            const Id snorm = m.Ext(
                GLSLstd450NMax, t_float_,
                {FBin(spv::OpFDiv, signed_float,
                      m.Op(spv::OpConvertUToF, t_float_, {Shr(maximum, Cu(1))})),
                 Cf(-1.0f)});
            // Format 6, signed normalised without a zero: (2x + 1) / (2^bits - 1).
            const Id snorm_no_zero =
                FBin(spv::OpFDiv, FBin(spv::OpFAdd, FBin(spv::OpFMul, signed_float, Cf(2.0f)), Cf(1.0f)),
                     m.Op(spv::OpConvertUToF, t_float_, {maximum}));
            const Id half = m.Op(spv::OpCompositeExtract, t_float_,
                                 {m.Ext(GLSLstd450UnpackHalf2x16, t_vec2, {raw}), 0});
            const Id as_float = Sel(is32, raw, Sel(is16, AsU(half), Cu(0)));
            const Id value =
                Sel(format_is(0), AsU(unorm),
                Sel(format_is(1), AsU(snorm), Sel(format_is(6), AsU(Config::Get().snorm_no_zero ? snorm_no_zero : snorm),
                Sel(format_is(2), AsU(raw_float),
                Sel(format_is(3), AsU(signed_float),
                Sel(format_is(4), raw, Sel(format_is(5), as_signed, as_float)))))));
            out[i] = Sel(Cmp(spv::OpULessThan, Cu(i), components), value, i == 3 ? one : Cu(0));
        }
        m.Do(spv::OpReturnValue,
             {m.Op(spv::OpCompositeConstruct, t_uvec4_, {out[0], out[1], out[2], out[3]})});
        m.EndFunction();
    }

    // ---- small expressions --------------------------------------------------------------------

    Id Cu(u32 value) { return m.ConstU(value); }
    Id Cf(float value) { return m.ConstF(value); }
    Id AsF(Id value) {
        Id& view = float_view_[value];
        if (view == 0) {
            view = m.Op(spv::OpBitcast, t_float_, {value});
        }
        return view;
    }
    Id AsU(Id value) { return m.Op(spv::OpBitcast, t_uint_, {value}); }
    Id AsI(Id value) { return m.Op(spv::OpBitcast, t_int_, {value}); }
    Id Bin(spv::Op op, Id a, Id b) { return m.Op(op, t_uint_, {a, b}); }
    // Every float multiply is decorated NoContraction: the PS4 never fuses a multiply with an add
    // that follows it (only v_fma_f32 is fused, as GLSL.std.450 Fma), while the driver would, and
    // the last bit it changes grows in chaotic float math (the particles' random numbers; the
    // compute check, docs/compute-check.md, found it).
    Id FBin(spv::Op op, Id a, Id b) {
        const Id result = m.Op(op, t_float_, {a, b});
        if (op == spv::OpFMul) {
            m.Decorate(result, spv::DecorationNoContraction);
        }
        return result;
    }
    Id Cmp(spv::Op op, Id a, Id b) { return m.Op(op, t_bool_, {a, b}); }
    Id Sel(Id condition, Id a, Id b) { return m.Op(spv::OpSelect, t_uint_, {condition, a, b}); }
    Id And(Id a, Id b) { return Bin(spv::OpBitwiseAnd, a, b); }
    Id Or(Id a, Id b) { return Bin(spv::OpBitwiseOr, a, b); }
    Id Xor(Id a, Id b) { return Bin(spv::OpBitwiseXor, a, b); }
    Id Not(Id a) { return m.Op(spv::OpNot, t_uint_, {a}); }
    Id Add(Id a, Id b) { return Bin(spv::OpIAdd, a, b); }
    Id Sub(Id a, Id b) { return Bin(spv::OpISub, a, b); }
    Id Mul(Id a, Id b) { return Bin(spv::OpIMul, a, b); }
    Id Shl(Id a, Id b) { return Bin(spv::OpShiftLeftLogical, a, b); }
    Id Shr(Id a, Id b) { return Bin(spv::OpShiftRightLogical, a, b); }
    Id Sar(Id a, Id b) { return Bin(spv::OpShiftRightArithmetic, a, b); }
    Id NotZero(Id a) { return Cmp(spv::OpINotEqual, a, Cu(0)); }
    Id BoolAnd(Id a, Id b) { return m.Op(spv::OpLogicalAnd, t_bool_, {a, b}); }
    Id BoolOr(Id a, Id b) { return m.Op(spv::OpLogicalOr, t_bool_, {a, b}); }
    Id BoolNot(Id a) { return m.Op(spv::OpLogicalNot, t_bool_, {a}); }
    Id Bit(Id condition) { return Sel(condition, Cu(1), Cu(0)); }
    // A float computation on two register values, back as a register value.
    Id FloatOp(spv::Op op, Id a, Id b) { return AsU(FBin(op, AsF(a), AsF(b))); }
    // The PS4's multiply-add (v_mad_f32, v_mac_f32, v_madak_f32, v_madmk_f32): the product is
    // rounded before the sum, as a multiply then an add. NoContraction keeps the driver from
    // fusing them into one fused multiply-add, which rounds once and leaves other low bits; float
    // math that magnifies them (the particles' random numbers) then drifts apart from the PS4's.
    // The compute check found it (docs/compute-check.md).
    Id MulAdd(Id a, Id b, Id c) {
        const Id product = FBin(spv::OpFMul, a, b); // NoContraction, as every multiply (FBin)
        const Id sum = FBin(spv::OpFAdd, product, c);
        m.Decorate(sum, spv::DecorationNoContraction);
        return sum;
    }
    Id FloatExt(GLSLstd450 op, Id a) { return m.Ext(op, t_float_, {a}); }

    // ---- registers ----------------------------------------------------------------------------

    Id ScalarVariable(u32 n) {
        n &= 127;
        if (scalar_[n] == 0) {
            scalar_[n] = m.Local(t_uint_, Cu(0));
        }
        return scalar_[n];
    }
    Id VectorVariable(u32 n) {
        n &= 255;
        if (vector_[n] == 0) {
            vector_[n] = m.Local(t_uint_, Cu(0));
        }
        return vector_[n];
    }
    // The value a register holds at this point of the block being written.
    Id S(u32 n) {
        n &= 127;
        if (scalar_value_[n] == 0) {
            scalar_value_[n] = m.Load(t_uint_, ScalarVariable(n));
        }
        return scalar_value_[n];
    }
    Id V(u32 n) {
        n &= 255;
        if (vector_value_[n] == 0) {
            vector_value_[n] = m.Load(t_uint_, VectorVariable(n));
        }
        return vector_value_[n];
    }
    void SetS(u32 n, Id value) {
        n &= 127;
        // EXEC has one bit per lane and one lane is modelled: only bit 0 exists. VCC is a lane
        // mask too, but programs also keep plain numbers in it: it is stored whole, and the
        // mask operations that write it keep it to one lane.
        if (n == kExec) {
            value = And(value, Cu(1));
        } else if (n == kExec + 1) {
            value = Cu(0);
        }
        ScalarVariable(n);
        scalar_value_[n] = value;
        scalar_dirty_[n] = true;
        if (n == kExec) {
            active_ = 0;
        }
    }
    // A block starts knowing nothing about the registers; values and views of another block may
    // not be used in this one.
    void BeginBlockValues() {
        std::memset(scalar_value_, 0, sizeof(scalar_value_));
        std::memset(vector_value_, 0, sizeof(vector_value_));
        std::memset(scalar_dirty_, 0, sizeof(scalar_dirty_));
        std::memset(vector_dirty_, 0, sizeof(vector_dirty_));
        scc_value_ = 0;
        scc_dirty_ = false;
        active_ = 0;
        float_view_.clear();
    }
    // Before control leaves the block: the registers it changed go to their variables.
    void StoreBlockValues() {
        for (u32 n = 0; n < 128; ++n) {
            if (scalar_dirty_[n]) {
                m.Store(scalar_[n], scalar_value_[n]);
                scalar_dirty_[n] = false;
            }
        }
        for (u32 n = 0; n < 256; ++n) {
            if (vector_dirty_[n]) {
                m.Store(vector_[n], vector_value_[n]);
                vector_dirty_[n] = false;
            }
        }
        if (scc_dirty_) {
            m.Store(scc_, scc_value_);
            scc_dirty_ = false;
        }
    }
    void SetPair(u32 n, Id low, Id high) {
        SetS(n, low);
        SetS(n + 1, high);
    }
    Id Active() {
        if (active_ == 0) {
            active_ = NotZero(And(S(kExec), Cu(1)));
        }
        return active_;
    }
    void SetV(u32 n, Id value) {
        n &= 255;
        attribute_held_[n] = false;
        if (exec_dynamic_ && !g_no_exec_select) {
            value = Sel(Active(), value, V(n));
        }
        VectorVariable(n);
        vector_value_[n] = value;
        vector_dirty_[n] = true;
    }
    Id Mask(u32 reg) { return NotZero(And(S(reg), Cu(1))); }
    // A compare's result: one bit per lane, and only for lanes that are running.
    Id MaskWord(Id bit) { return Bit(exec_dynamic_ ? BoolAnd(bit, Active()) : bit); }
    Id Scc() {
        if (scc_ == 0) {
            scc_ = m.Local(t_bool_, m.ConstBool(false));
        }
        if (scc_value_ == 0) {
            scc_value_ = m.Load(t_bool_, scc_);
        }
        return scc_value_;
    }
    void SetScc(Id condition) {
        if (scc_ == 0) {
            scc_ = m.Local(t_bool_, m.ConstBool(false));
        }
        scc_value_ = condition;
        scc_dirty_ = true;
    }
    // "Some lane has this bit set." On the GPU a program's flow belongs to the whole wave: a
    // branch is taken or not for all its lanes at once. The lanes that matter to one another are
    // the four pixels of a quad, because texture reads take their slopes from the neighbours. So
    // a pixel program asks the other three through the screen-space derivatives, which keeps the
    // flow the same for the four, as on the GPU. A vertex has no neighbours: its lane is all.
    Id AnyLane(Id mask) {
        const Id mine = And(mask, Cu(1));
        if (stage_ == Stage::Compute && compute_ != nullptr && compute_->lockstep) {
            return GroupAny(NotZero(mine));
        }
        if (stage_ == Stage::Compute && compute_ != nullptr && compute_->wave_votes) {
            // The threads of a compute group run in subgroups on the card (32 on NVIDIA, a half
            // of the PS4's wave of 64): "some lane" is asked of the subgroup's threads that are
            // here. A skipped stretch (execz) is then skipped by all of them or by none, and they
            // stay in step; a thread whose lane is off goes through with its writes masked.
            if (!votes_declared_) {
                votes_declared_ = true;
                m.Capability(spv::CapabilityGroupNonUniform);
                m.Capability(spv::CapabilityGroupNonUniformVote);
            }
            return m.Op(spv::OpGroupNonUniformAny, t_bool_, {Cu(spv::ScopeSubgroup), NotZero(mine)});
        }
        if (stage_ != Stage::Pixel) {
            return NotZero(mine);
        }
        const Id value = m.Op(spv::OpConvertUToF, t_float_, {mine});
        const Id column = m.Ext(
            GLSLstd450FMax, t_float_,
            {value, FloatExt(GLSLstd450FAbs, m.Op(spv::OpDPdyFine, t_float_, {value}))});
        const Id quad = m.Ext(
            GLSLstd450FMax, t_float_,
            {column, FloatExt(GLSLstd450FAbs, m.Op(spv::OpDPdxFine, t_float_, {column}))});
        return Cmp(spv::OpFOrdGreaterThan, quad, Cf(0.5f));
    }
    // "Some thread of the group has this", for a program run in lockstep (ComputeSetup::lockstep):
    // every thread ORs its answer into one of three words of the group's memory, all wait, all
    // read the word. Meanwhile each clears the word two votes ahead: the barrier of the next vote
    // keeps that clearing apart from both the reads of the vote before and the next use of the
    // word. The words start cleared (WritePrologue). Called only where every thread of the group
    // is, which holds because every branch of such a program is decided here.
    Id GroupAny(Id condition) {
        const Id word_pointer = m.Pointer(spv::StorageClassWorkgroup, t_uint_);
        if (group_votes_ == 0) {
            group_votes_ = m.Global(m.Array(t_uint_, 3), spv::StorageClassWorkgroup);
            vote_turn_ = m.Local(t_uint_, Cu(0));
        }
        const Id turn = m.Load(t_uint_, vote_turn_);
        const Id word = m.Op(spv::OpAccessChain, word_pointer, {group_votes_, m.Op(spv::OpUMod, t_uint_, {turn, Cu(3)})});
        m.Op(spv::OpAtomicOr, t_uint_, {word, Cu(2), Cu(0), Bit(condition)}); // scope: workgroup
        m.Do(spv::OpControlBarrier, {Cu(2), Cu(2), Cu(0x108)}); // acquire-release, workgroup memory
        const Id any = NotZero(m.Op(spv::OpAtomicLoad, t_uint_, {word, Cu(2), Cu(0)}));
        const Id ahead = m.Op(spv::OpAccessChain, word_pointer,
                              {group_votes_, m.Op(spv::OpUMod, t_uint_, {Add(turn, Cu(2)), Cu(3)})});
        m.Do(spv::OpAtomicStore, {ahead, Cu(2), Cu(0), Cu(0)});
        m.Store(vote_turn_, Add(turn, Cu(1)));
        return any;
    }
    // After a buffer store of a program run in lockstep: the stores of all the group's threads
    // are done and seen before any of them reads on (the wave on the PS4 runs them in one step).
    void LockstepBarrier() {
        if (stage_ == Stage::Compute && compute_ != nullptr && compute_->lockstep) {
            // acquire-release; storage buffers and the group's memory
            m.Do(spv::OpControlBarrier, {Cu(2), Cu(2), Cu(0x148)});
        }
    }
    // A 64-bit value that is a lane mask (bit 0 = this lane) or, rarely, plain data.
    Id MaskNotZero(Id low, Id high) {
        return BoolOr(AnyLane(low), NotZero(Or(And(low, Cu(0xFFFFFFFEu)), high)));
    }
    Id PairIsZero(u32 n) { return BoolNot(MaskNotZero(S(n), S(n + 1))); }

    Id Operand(u32 n, const Inst& in) {
        if (n >= 256) {
            return V(n - 256);
        }
        if (n <= 127) {
            return S(n);
        }
        if (n <= 192) {
            return Cu(n - 128);
        }
        if (n <= 208) {
            return Cu(static_cast<u32>(-static_cast<s32>(n - 192)));
        }
        switch (n) {
        case 240: return Cu(std::bit_cast<u32>(0.5f));
        case 241: return Cu(std::bit_cast<u32>(-0.5f));
        case 242: return Cu(std::bit_cast<u32>(1.0f));
        case 243: return Cu(std::bit_cast<u32>(-1.0f));
        case 244: return Cu(std::bit_cast<u32>(2.0f));
        case 245: return Cu(std::bit_cast<u32>(-2.0f));
        case 246: return Cu(std::bit_cast<u32>(4.0f));
        case 247: return Cu(std::bit_cast<u32>(-4.0f));
        case 251: return Bit(PairIsZero(kVcc));
        case 252: return Bit(PairIsZero(kExec));
        case 253: return Bit(Scc());
        case 255: return Cu(in.literal);
        default: return Cu(0);
        }
    }
    struct Pair {
        Id low, high;
    };
    Pair Operand64(u32 n, const Inst& in) {
        if (n <= 127) {
            return {S(n), S(n + 1)};
        }
        if (n >= 193 && n <= 208) {
            return {Cu(static_cast<u32>(-static_cast<s32>(n - 192))), Cu(0xFFFFFFFFu)};
        }
        return {Operand(n, in), Cu(0)};
    }

    void Fail(const char* what, const Inst& in) {
        if (error_.empty()) {
            error_ = Describe(what, in);
        }
    }

    // ---- instructions -------------------------------------------------------------------------

    Id CompareFloat(u32 kind, Id a, Id b) {
        const Id fa = AsF(a), fb = AsF(b);
        const auto unordered = [&] {
            return BoolOr(m.Op(spv::OpIsNan, t_bool_, {fa}), m.Op(spv::OpIsNan, t_bool_, {fb}));
        };
        switch (kind & 15) {
        case 0: return m.ConstBool(false);
        case 1: return Cmp(spv::OpFOrdLessThan, fa, fb);
        case 2: return Cmp(spv::OpFOrdEqual, fa, fb);
        case 3: return Cmp(spv::OpFOrdLessThanEqual, fa, fb);
        case 4: return Cmp(spv::OpFOrdGreaterThan, fa, fb);
        case 5: return Cmp(spv::OpFOrdNotEqual, fa, fb);
        case 6: return Cmp(spv::OpFOrdGreaterThanEqual, fa, fb);
        case 7: return BoolNot(unordered());
        case 8: return unordered();
        case 9: return Cmp(spv::OpFUnordLessThan, fa, fb);
        case 10: return Cmp(spv::OpFUnordEqual, fa, fb);
        case 11: return Cmp(spv::OpFUnordLessThanEqual, fa, fb);
        case 12: return Cmp(spv::OpFUnordGreaterThan, fa, fb);
        case 13: return Cmp(spv::OpFUnordNotEqual, fa, fb);
        case 14: return Cmp(spv::OpFUnordGreaterThanEqual, fa, fb);
        default: return m.ConstBool(true);
        }
    }
    Id CompareInt(u32 kind, Id a, Id b, bool is_signed) {
        switch (kind & 7) {
        case 0: return m.ConstBool(false);
        case 1: return Cmp(is_signed ? spv::OpSLessThan : spv::OpULessThan, a, b);
        case 2: return Cmp(spv::OpIEqual, a, b);
        case 3: return Cmp(is_signed ? spv::OpSLessThanEqual : spv::OpULessThanEqual, a, b);
        case 4: return Cmp(is_signed ? spv::OpSGreaterThan : spv::OpUGreaterThan, a, b);
        case 5: return Cmp(spv::OpINotEqual, a, b);
        case 6: return Cmp(is_signed ? spv::OpSGreaterThanEqual : spv::OpUGreaterThanEqual, a, b);
        default: return m.ConstBool(true);
        }
    }

    bool EmitCompare(u32 op, Id a, Id b, u32 result_reg) {
        Id bit;
        bool also_exec;
        if (op < 0x20 || (op >= 0x40 && op < 0x60)) {
            bit = CompareFloat(op, a, b);
            also_exec = (op & 0x10) != 0;
        } else if ((op >= 0x80 && op < 0x88) || (op >= 0x90 && op < 0x98)) {
            bit = CompareInt(op, a, b, true);
            also_exec = op >= 0x90;
        } else if ((op >= 0xC0 && op < 0xC8) || (op >= 0xD0 && op < 0xD8)) {
            bit = CompareInt(op, a, b, false);
            also_exec = op >= 0xD0;
        } else if (op == 0x88 || op == 0x98) {
            // Which kind of number the float is, tested against a set of kinds: bit 0 and 1 the
            // two not-a-numbers, 2 minus infinity, 3 negative, 4 negative tiny, 5 minus zero, then
            // the positive ones mirrored: 6 zero, 7 tiny, 8 positive, 9 infinity.
            const Id negative = NotZero(Shr(a, Cu(31)));
            const Id exponent = And(Shr(a, Cu(23)), Cu(0xFF)), fraction = And(a, Cu(0x7FFFFF));
            const Id all_ones = Cmp(spv::OpIEqual, exponent, Cu(255));
            const Id no_fraction = Cmp(spv::OpIEqual, fraction, Cu(0));
            const Id kind = Sel(all_ones,
                                Sel(no_fraction, Sel(negative, Cu(2), Cu(9)), And(Shr(a, Cu(22)), Cu(1))),
                                Sel(Cmp(spv::OpIEqual, exponent, Cu(0)),
                                    Sel(no_fraction, Sel(negative, Cu(5), Cu(6)), Sel(negative, Cu(4), Cu(7))),
                                    Sel(negative, Cu(3), Cu(8))));
            bit = NotZero(And(Shr(b, kind), Cu(1)));
            also_exec = op == 0x98;
        } else {
            return false;
        }
        const Id word = MaskWord(bit);
        SetPair(result_reg, word, Cu(0));
        if (also_exec) {
            SetPair(kExec, word, Cu(0));
        }
        return true;
    }

    Id SignExtend24(Id value) { return Sar(Shl(value, Cu(8)), Cu(8)); }

    // A compute thread's lane in its wave of 64: the GPU cuts a group into waves in the order of
    // the threads' flat index in the group.
    Id LaneId() {
        if (lane_input_ == 0) {
            lane_input_ = m.Global(t_uint_, spv::StorageClassInput);
            m.Decorate(lane_input_, spv::DecorationBuiltIn, {spv::BuiltInLocalInvocationIndex});
        }
        return And(m.Load(t_uint_, lane_input_), Cu(63));
    }

    bool EmitVop2(u32 op, u32 d, Id a, Id b, const Inst& in) {
        using namespace Vop2;
        switch (op) {
        case kVCndmaskB32: SetV(d, Sel(Mask(kVcc), b, a)); return true;
        case kVAddF32: SetV(d, FloatOp(spv::OpFAdd, a, b)); return true;
        case kVSubF32: SetV(d, FloatOp(spv::OpFSub, a, b)); return true;
        case kVSubrevF32: SetV(d, FloatOp(spv::OpFSub, b, a)); return true;
        case kVMulF32:
        case kVMulLegacyF32: SetV(d, FloatOp(spv::OpFMul, a, b)); return true;
        case kVMinF32:
        case kVMinLegacyF32: SetV(d, AsU(m.Ext(GLSLstd450NMin, t_float_, {AsF(a), AsF(b)}))); return true;
        case kVMaxF32:
        case kVMaxLegacyF32: SetV(d, AsU(m.Ext(GLSLstd450NMax, t_float_, {AsF(a), AsF(b)}))); return true;
        case kVMinI32: SetV(d, Sel(Cmp(spv::OpSLessThan, a, b), a, b)); return true;
        case kVMaxI32: SetV(d, Sel(Cmp(spv::OpSGreaterThan, a, b), a, b)); return true;
        case kVMinU32: SetV(d, Sel(Cmp(spv::OpULessThan, a, b), a, b)); return true;
        case kVMaxU32: SetV(d, Sel(Cmp(spv::OpUGreaterThan, a, b), a, b)); return true;
        case kVLshrB32: SetV(d, Shr(a, And(b, Cu(31)))); return true;
        case kVLshrrevB32: SetV(d, Shr(b, And(a, Cu(31)))); return true;
        case kVAshrI32: SetV(d, Sar(a, And(b, Cu(31)))); return true;
        case kVAshrrevI32: SetV(d, Sar(b, And(a, Cu(31)))); return true;
        case kVLshlB32: SetV(d, Shl(a, And(b, Cu(31)))); return true;
        case kVLshlrevB32: SetV(d, Shl(b, And(a, Cu(31)))); return true;
        // Adds the number of lanes below this one that are set in the mask `a` (_lo: lanes 0..31,
        // _hi: 32..63). A mask held in a register is a lane mask of the one lane modelled, which
        // has none below it: append and consume count per thread. A constant mask (-1: every
        // lane) asks for the lane's number, which compute programs use to give each lane its
        // own place in the group's memory (six particle programs keep values there that do not
        // fit in their registers): there the real lane is needed.
        case kVMbcntLoU32B32:
        case kVMbcntHiU32B32: {
            const u32 code = in.format == Format::Vop3 ? (in.w1 & 0x1FF) : (in.w0 & 0x1FF);
            const bool constant = (code >= 128 && code <= 208) || (code >= 240 && code <= 247) || code == 255;
            if (!constant || stage_ != Stage::Compute) {
                SetV(d, b);
                return true;
            }
            const Id lane = LaneId();
            const Id low = Cmp(spv::OpULessThan, lane, Cu(32));
            const Id under = Sub(Shl(Cu(1), And(lane, Cu(31))), Cu(1)); // the lanes below, in its half
            const Id below = op == kVMbcntLoU32B32 ? Sel(low, under, Cu(0xFFFFFFFFu)) : Sel(low, Cu(0), under);
            SetV(d, Add(m.Op(spv::OpBitCount, t_uint_, {And(a, below)}), b));
            return true;
        }
        case kVAndB32: SetV(d, And(a, b)); return true;
        case kVOrB32: SetV(d, Or(a, b)); return true;
        case kVXorB32: SetV(d, Xor(a, b)); return true;
        case kVBfmB32:
            SetV(d, Shl(Sub(Shl(Cu(1), And(a, Cu(31))), Cu(1)), And(b, Cu(31))));
            return true;
        case kVMacF32: SetV(d, AsU(MulAdd(AsF(a), AsF(b), AsF(V(d))))); return true;
        case kVMadmkF32: SetV(d, AsU(MulAdd(AsF(a), AsF(Cu(in.literal)), AsF(b)))); return true;
        case kVMadakF32: SetV(d, AsU(MulAdd(AsF(a), AsF(b), AsF(Cu(in.literal))))); return true;
        case kVAddI32: {
            const Id sum = Add(a, b);
            const Id carry = MaskWord(Cmp(spv::OpULessThan, sum, a));
            SetV(d, sum);
            SetPair(kVcc, carry, Cu(0));
            return true;
        }
        case kVSubI32: {
            const Id borrow = MaskWord(Cmp(spv::OpUGreaterThan, b, a));
            SetV(d, Sub(a, b));
            SetPair(kVcc, borrow, Cu(0));
            return true;
        }
        case kVSubrevI32: {
            const Id borrow = MaskWord(Cmp(spv::OpUGreaterThan, a, b));
            SetV(d, Sub(b, a));
            SetPair(kVcc, borrow, Cu(0));
            return true;
        }
        case kVAddcU32: {
            const Id partial = Add(a, b);
            const Id sum = Add(partial, Bit(Mask(kVcc)));
            const Id carry = MaskWord(BoolOr(Cmp(spv::OpULessThan, partial, a),
                                             Cmp(spv::OpULessThan, sum, partial)));
            SetV(d, sum);
            SetPair(kVcc, carry, Cu(0));
            return true;
        }
        case kVMulI32I24: SetV(d, Mul(SignExtend24(a), SignExtend24(b))); return true;
        case kVBcntU32B32: SetV(d, Add(m.Op(spv::OpBitCount, t_uint_, {a}), b)); return true;
        case kVCvtPkrtzF16F32: // two floats as 16-bit floats in one word, the first in the low half
            SetV(d, m.Ext(GLSLstd450PackHalf2x16, t_uint_,
                          {m.Op(spv::OpCompositeConstruct, t_vec2_, {AsF(a), AsF(b)})}));
            return true;
        case kVCvtPknormU16F32:
        case kVCvtPknormI16F32: { // the same with 16-bit normalised integers
            const bool is_signed = op == kVCvtPknormI16F32;
            const auto half = [&](Id x) {
                const Id clamped = m.Ext(GLSLstd450NClamp, t_float_,
                                         {AsF(x), Cf(is_signed ? -1.0f : 0.0f), Cf(1.0f)});
                const Id scaled = FloatExt(GLSLstd450Round,
                                           FBin(spv::OpFMul, clamped, Cf(is_signed ? 32767.0f : 65535.0f)));
                return is_signed ? And(AsU(m.Op(spv::OpConvertFToS, t_int_, {scaled})), Cu(0xFFFF))
                                 : m.Op(spv::OpConvertFToU, t_uint_, {scaled});
            };
            const Id low = half(a);
            SetV(d, Or(low, Shl(half(b), Cu(16))));
            return true;
        }
        default: return false;
        }
    }

    Id FloatToUint(Id value) {
        const Id f = AsF(value);
        const Id clamped = m.Ext(GLSLstd450NClamp, t_float_, {f, Cf(0.0f), Cf(4294967040.0f)});
        const Id converted = m.Op(spv::OpConvertFToU, t_uint_, {clamped});
        return Sel(Cmp(spv::OpFOrdGreaterThanEqual, f, Cf(4294967296.0f)), Cu(0xFFFFFFFFu), converted);
    }
    Id FloatToInt(Id value) {
        const Id f = AsF(value);
        const Id clamped =
            m.Ext(GLSLstd450NClamp, t_float_, {f, Cf(-2147483648.0f), Cf(2147483520.0f)});
        const Id converted = AsU(m.Op(spv::OpConvertFToS, t_int_, {clamped}));
        return Sel(m.Op(spv::OpIsNan, t_bool_, {f}), Cu(0),
                   Sel(Cmp(spv::OpFOrdGreaterThanEqual, f, Cf(2147483648.0f)), Cu(0x7FFFFFFFu),
                       converted));
    }
    // The float result of a one-operand instruction, or 0 when `op` is not one of those.
    Id FloatVop1(u32 op, Id fa) {
        using namespace Vop1;
        switch (op) {
        case kVFractF32: return FBin(spv::OpFSub, fa, FloatExt(GLSLstd450Floor, fa));
        case kVTruncF32: return FloatExt(GLSLstd450Trunc, fa);
        case kVCeilF32: return FloatExt(GLSLstd450Ceil, fa);
        case kVRndneF32: return FloatExt(GLSLstd450RoundEven, fa);
        case kVFloorF32: return FloatExt(GLSLstd450Floor, fa);
        case kVExpF32: return FloatExt(GLSLstd450Exp2, fa);
        case kVLogF32:
        case kVLogClampF32: return FloatExt(GLSLstd450Log2, fa);
        case kVRcpF32:
        case kVRcpClampF32:
        case kVRcpLegacyF32:
        case kVRcpIflagF32: return FBin(spv::OpFDiv, Cf(1.0f), fa);
        case kVRsqF32:
        case kVRsqClampF32:
        case kVRsqLegacyF32: return FloatExt(GLSLstd450InverseSqrt, fa);
        case kVSqrtF32: return FloatExt(GLSLstd450Sqrt, fa);
        // The GPU takes the angle in turns: sin and cos of 2 pi times the operand (the legacy
        // build does the same).
        case kVSinF32: return FloatExt(GLSLstd450Sin, FBin(spv::OpFMul, fa, Cf(6.28318530718f)));
        case kVCosF32: return FloatExt(GLSLstd450Cos, FBin(spv::OpFMul, fa, Cf(6.28318530718f)));
        default: return 0;
        }
    }

    bool EmitVop1(u32 op, u32 d, Id a) {
        using namespace Vop1;
        switch (op) {
        case kVNop: return true;
        case kVMovB32: SetV(d, a); return true;
        case kVCvtF32I32: SetV(d, AsU(m.Op(spv::OpConvertSToF, t_float_, {AsI(a)}))); return true;
        case kVCvtF32U32: SetV(d, AsU(m.Op(spv::OpConvertUToF, t_float_, {a}))); return true;
        case kVCvtU32F32: SetV(d, FloatToUint(WholeIfAttribute(a))); return true;
        case kVCvtI32F32: SetV(d, FloatToInt(WholeIfAttribute(a))); return true;
        case kVNotB32: SetV(d, Not(a)); return true;
        case kVBfrevB32: SetV(d, m.Op(spv::OpBitReverse, t_uint_, {a})); return true; // the bits in reverse order
        default: break;
        }
        const Id result = FloatVop1(op, AsF(a));
        if (result == 0) {
            return false;
        }
        SetV(d, AsU(result));
        return true;
    }

    bool EmitVop3(const Inst& in) {
        using namespace Vop3;
        const u32 w0 = in.w0, w1 = in.w1;
        const u32 op = (w0 >> 17) & 0x1FF;
        const u32 d = w0 & 0xFF;
        const u32 abs_bits = (w0 >> 8) & 7;
        const bool clamp = ((w0 >> 11) & 1) != 0;
        const u32 neg_bits = w1 >> 29;
        const u32 omod = (w1 >> 27) & 3;
        // In the PS4 Pro programs (operand 249 somewhere: Program::sdwa_encoding) three of these
        // numbers cannot mean what they mean on the base GPU: AA2BB7C0 and 3CB121FC use 365
        // (v_div_scale_f32 here) 14 times on whole numbers, thread number plus group number and 1
        // ((v1, s15, 1) and (v1, s15, s14), each then ANDed with 1), with bits 8..14 naming s[0:1],
        // which hold the descriptor their image_load reads later; 326 (v_cubetc_f32) on a thread
        // number, 1 and a 0/1 flag, then shifted right as an integer; 369 (v_msad_u8) on three 0/1
        // flags, then ORed and compared with zero. What the Pro's GPU does for them is not written
        // anywhere this project has read: translated with their base meaning, the programs would
        // compute nonsense and overwrite their own descriptor. Refused, by name.
        if (p_.sdwa_encoding && (op == kVDivScaleF32 || op == kVCubetcF32 || op == kVMsadU8)) {
            Fail("a PS4 Pro program (operand 249) uses this VOP3 number, whose meaning on the Pro differs", in);
            return true;
        }
        if (op == kVMulF64 || op == kVAddF64 || op == kVFmaF64 || op == kVMinF64 || op == kVMaxF64) {
            const Id x = DoubleOperand(w1 & 0x1FF, in), y = DoubleOperand((w1 >> 9) & 0x1FF, in);
            const Id t = DoubleType();
            SetDouble(d, op == kVMulF64   ? m.Op(spv::OpFMul, t, {x, y})
                         : op == kVAddF64 ? m.Op(spv::OpFAdd, t, {x, y})
                         : op == kVMinF64 ? m.Ext(GLSLstd450NMin, t, {x, y})
                         : op == kVMaxF64 ? m.Ext(GLSLstd450NMax, t, {x, y})
                                          : m.Ext(GLSLstd450Fma, t, {x, y, DoubleOperand((w1 >> 18) & 0x1FF, in)}));
            return true;
        }
        if (op >= 384 && EmitWideVop1(op - 384, d, w1 & 0x1FF, in)) {
            return true;
        }
        if (op == kVDivScaleF32) {
            // The first step of the GPU's exact division (v_div_fmas_f32 and v_div_fixup_f32 come
            // after it): numbers in the usual range are not scaled, so the first operand goes
            // through (with its sign modifier) and the flag that would ask v_div_fmas_f32 to undo a
            // scaling is off. VOP3b: bits 8..14 name that flag's register, so no abs or clamp.
            Id value = Operand(w1 & 0x1FF, in);
            if (((w1 >> 29) & 1) != 0) {
                value = AsU(m.Op(spv::OpFNegate, t_float_, {AsF(value)}));
            }
            SetV(d, value);
            SetS((w0 >> 8) & 0x7F, MaskWord(m.ConstBool(false)));
            return true;
        }
        if (op == kVMadU64U32) {
            // Two 32-bit numbers multiplied, plus a 64-bit one; the result takes two registers and
            // the carry out of it goes to the scalar register bits 8..14 name.
            const u32 third = (w1 >> 18) & 0x1FF;
            Id add_low, add_high;
            if (third >= 256) {
                add_low = V(third - 256);
                add_high = V(third - 255);
            } else if (third <= 127) {
                add_low = S(third);
                add_high = S(third + 1);
            } else {
                add_low = Operand(third, in);
                add_high = third >= 193 && third <= 208 ? Cu(0xFFFFFFFFu) : Cu(0);
            }
            const Id product = m.Op(spv::OpUMulExtended, MulExtendedType(),
                                    {Operand(w1 & 0x1FF, in), Operand((w1 >> 9) & 0x1FF, in)});
            const Id low = m.Op(spv::OpCompositeExtract, t_uint_, {product, 0});
            const Id high = m.Op(spv::OpCompositeExtract, t_uint_, {product, 1});
            const Id sum_low = Add(low, add_low);
            const Id carry_low = Sel(Cmp(spv::OpULessThan, sum_low, low), Cu(1), Cu(0));
            const Id partial = Add(high, add_high);
            const Id sum_high = Add(partial, carry_low);
            const Id carry = m.Op(spv::OpLogicalOr, t_bool_,
                                  {Cmp(spv::OpULessThan, partial, high), Cmp(spv::OpULessThan, sum_high, partial)});
            SetV(d, sum_low);
            SetV(d + 1, sum_high);
            SetS((w0 >> 8) & 0x7F, MaskWord(carry));
            return true;
        }
        const Id a_raw = Operand(w1 & 0x1FF, in);
        const Id b_raw = Operand((w1 >> 9) & 0x1FF, in);
        const Id c_raw = Operand((w1 >> 18) & 0x1FF, in);
        const auto modified = [&](Id raw, u32 index) {
            const bool absolute = ((abs_bits >> index) & 1) != 0, negate = ((neg_bits >> index) & 1) != 0;
            if (!absolute && !negate) {
                return raw;
            }
            Id value = AsF(raw);
            if (absolute) {
                value = FloatExt(GLSLstd450FAbs, value);
            }
            if (negate) {
                value = m.Op(spv::OpFNegate, t_float_, {value});
            }
            return AsU(value);
        };
        const Id a = modified(a_raw, 0), b = modified(b_raw, 1), c = modified(c_raw, 2);
        const auto float_result = [&](Id value) {
            if (omod != 0) {
                value = FBin(spv::OpFMul, value, Cf(omod == 1 ? 2.0f : omod == 2 ? 4.0f : 0.5f));
            }
            if (clamp) {
                value = m.Ext(GLSLstd450NClamp, t_float_, {value, Cf(0.0f), Cf(1.0f)});
            }
            SetV(d, AsU(value));
        };
        const auto fa = [&] { return AsF(a); };
        const auto fb = [&] { return AsF(b); };
        const auto fc = [&] { return AsF(c); };

        if (op < 256) {
            return EmitCompare(op, a, b, d & 127);
        }
        if (op < 320) {
            const u32 op2 = op - 256;
            switch (op2) {
            case Vop2::kVCndmaskB32: SetV(d, Sel(Mask((w1 >> 18) & 0x7F), b, a)); return true;
            case Vop2::kVAddF32: float_result(FBin(spv::OpFAdd, fa(), fb())); return true;
            case Vop2::kVSubF32: float_result(FBin(spv::OpFSub, fa(), fb())); return true;
            case Vop2::kVSubrevF32: float_result(FBin(spv::OpFSub, fb(), fa())); return true;
            case Vop2::kVMulF32:
            case Vop2::kVMulLegacyF32: float_result(FBin(spv::OpFMul, fa(), fb())); return true;
            case Vop2::kVMinF32: float_result(m.Ext(GLSLstd450NMin, t_float_, {fa(), fb()})); return true;
            case Vop2::kVMaxF32: float_result(m.Ext(GLSLstd450NMax, t_float_, {fa(), fb()})); return true;
            case Vop2::kVMacF32: float_result(MulAdd(fa(), fb(), AsF(V(d)))); return true;
            case Vop2::kVAddcU32: {
                const Id sum = Add(Add(a_raw, b_raw), Bit(Mask((w1 >> 18) & 0x7F)));
                SetV(d, sum);
                return true;
            }
            default: return EmitVop2(op2, d, a, b, in);
            }
        }
        if (op >= 384) {
            const u32 op1 = op - 384;
            if (op1 == Vop1::kVMovB32) {
                SetV(d, a);
                return true;
            }
            const Id result = FloatVop1(op1, fa());
            if (result != 0) {
                float_result(result);
                return true;
            }
            return EmitVop1(op1, d, a);
        }
        const auto minimum = [&](Id x, Id y) { return m.Ext(GLSLstd450NMin, t_float_, {x, y}); };
        const auto maximum = [&](Id x, Id y) { return m.Ext(GLSLstd450NMax, t_float_, {x, y}); };
        switch (op) {
        case kVMadF32:
        case kVMadLegacyF32: float_result(MulAdd(fa(), fb(), fc())); return true;
        case kVFmaF32: float_result(m.Ext(GLSLstd450Fma, t_float_, {fa(), fb(), fc()})); return true; // fused
        case kVDivFmasF32: // the scaling it would undo is never made (kVDivScaleF32): a fused multiply-add
            float_result(m.Ext(GLSLstd450Fma, t_float_, {fa(), fb(), fc()}));
            return true;
        case kVDivFixupF32: // the quotient checked for zeros, infinities and not-a-numbers: the division
            float_result(FBin(spv::OpFDiv, fc(), fb()));
            return true;
        case kVMin3F32: float_result(minimum(fa(), minimum(fb(), fc()))); return true;
        case kVMax3F32: float_result(maximum(fa(), maximum(fb(), fc()))); return true;
        case kVMed3F32:
            float_result(maximum(minimum(fa(), fb()), minimum(maximum(fa(), fb()), fc())));
            return true;
        case kVSadU32:
            SetV(d, Add(Sel(Cmp(spv::OpUGreaterThan, a_raw, b_raw), Sub(a_raw, b_raw), Sub(b_raw, a_raw)),
                        c_raw));
            return true;
        case kVBfeU32:
        case kVBfeI32: {
            const Id offset = And(b_raw, Cu(31)), width = And(c_raw, Cu(31));
            const Id field = And(Shr(a_raw, offset), Sub(Shl(Cu(1), width), Cu(1)));
            Id value = field;
            if (op == kVBfeI32) {
                const Id spare = And(Sub(Cu(32), width), Cu(31));
                value = Sar(Shl(field, spare), spare);
            }
            SetV(d, Sel(Cmp(spv::OpIEqual, width, Cu(0)), Cu(0), value));
            return true;
        }
        case kVBfiB32: SetV(d, Or(And(a_raw, b_raw), And(Not(a_raw), c_raw))); return true;
        case kVMin3I32:
        case kVMin3U32:
        case kVMax3I32:
        case kVMax3U32: {
            const bool smaller = op == kVMin3I32 || op == kVMin3U32;
            const bool is_signed = op == kVMin3I32 || op == kVMax3I32;
            const auto pick = [&](Id x, Id y) {
                const spv::Op less = is_signed ? spv::OpSLessThan : spv::OpULessThan;
                return smaller ? Sel(Cmp(less, x, y), x, y) : Sel(Cmp(less, x, y), y, x);
            };
            SetV(d, pick(pick(a_raw, b_raw), c_raw));
            return true;
        }
        case kVMulLoU32:
        case kVMulLoI32: SetV(d, Mul(a_raw, b_raw)); return true;
        case kVMulHiU32:
        case kVMulHiI32: {
            const Id pair_type = MulExtendedType();
            const Id product = m.Op(op == kVMulHiU32 ? spv::OpUMulExtended : spv::OpSMulExtended,
                                    pair_type, {a_raw, b_raw});
            SetV(d, m.Op(spv::OpCompositeExtract, t_uint_, {product, 1}));
            return true;
        }
        case kVCubeidF32:
        case kVCubescF32:
        case kVCubetcF32:
        case kVCubemaF32: {
            // A direction (x, y, z) as a place on one of a cube's six faces: the face is the one
            // the longest component points at (z wins ties, then y); its number is 0, 1 for +x,
            // -x, then 2, 3 for y and 4, 5 for z. The four instructions give the face number, the
            // two coordinates on the face (before the division by the longest component) and
            // twice the longest component.
            const Id x = fa(), y = fb(), z = fc();
            const auto magnitude = [&](Id v) { return FloatExt(GLSLstd450FAbs, v); };
            const auto negative = [&](Id v) { return Cmp(spv::OpFOrdLessThan, v, Cf(0.0f)); };
            const auto minus = [&](Id v) { return m.Op(spv::OpFNegate, t_float_, {v}); };
            const auto pick = [&](Id condition, Id yes, Id no) {
                return m.Op(spv::OpSelect, t_float_, {condition, yes, no});
            };
            const Id z_longest = BoolAnd(Cmp(spv::OpFOrdGreaterThanEqual, magnitude(z), magnitude(x)),
                                         Cmp(spv::OpFOrdGreaterThanEqual, magnitude(z), magnitude(y)));
            const Id y_longest = Cmp(spv::OpFOrdGreaterThanEqual, magnitude(y), magnitude(x));
            Id result;
            if (op == kVCubeidF32) {
                result = pick(z_longest, pick(negative(z), Cf(5.0f), Cf(4.0f)),
                              pick(y_longest, pick(negative(y), Cf(3.0f), Cf(2.0f)),
                                   pick(negative(x), Cf(1.0f), Cf(0.0f))));
            } else if (op == kVCubescF32) {
                result = pick(z_longest, pick(negative(z), minus(x), x),
                              pick(y_longest, x, pick(negative(x), z, minus(z))));
            } else if (op == kVCubetcF32) {
                result = pick(z_longest, minus(y),
                              pick(y_longest, pick(negative(y), minus(z), z), minus(y)));
            } else {
                result = FBin(spv::OpFMul, Cf(2.0f), pick(z_longest, z, pick(y_longest, y, x)));
            }
            float_result(result);
            return true;
        }
        case kVMadI32I24: SetV(d, Add(Mul(SignExtend24(a_raw), SignExtend24(b_raw)), c_raw)); return true;
        case kVMadU32U24:
            SetV(d, Add(Mul(And(a_raw, Cu(0xFFFFFF)), And(b_raw, Cu(0xFFFFFF))), c_raw));
            return true;
        default: return false;
        }
    }
    Id MulExtendedType() {
        if (mul_extended_type_ == 0) {
            mul_extended_type_ = m.Struct({t_uint_, t_uint_});
        }
        return mul_extended_type_;
    }

    bool EmitSop2(const Inst& in) {
        using namespace Sop2;
        const u32 op = (in.w0 >> 23) & 0x7F, d = (in.w0 >> 16) & 0x7F;
        const u32 a_n = in.w0 & 0xFF, b_n = (in.w0 >> 8) & 0xFF;
        const bool mask_register = (d & 0x7E) == kExec || (d & 0x7E) == kVcc;
        switch (op) {
        case kSAndB64:
        case kSOrB64:
        case kSXorB64:
        case kSAndn2B64:
        case kSOrn2B64:
        case kSNandB64:
        case kSNorB64:
        case kSXnorB64: {
            const Pair a = Operand64(a_n, in), b = Operand64(b_n, in);
            const auto half = [&](Id x, Id y) {
                switch (op) {
                case kSAndB64: return And(x, y);
                case kSOrB64: return Or(x, y);
                case kSXorB64: return Xor(x, y);
                case kSAndn2B64: return And(x, Not(y));
                case kSOrn2B64: return Or(x, Not(y));
                case kSNandB64: return Not(And(x, y));
                case kSNorB64: return Not(Or(x, y));
                default: return Not(Xor(x, y));
                }
            };
            Id low = half(a.low, b.low), high = half(a.high, b.high);
            if (mask_register) {
                low = And(low, Cu(1));
                high = Cu(0);
            }
            SetPair(d, low, high);
            SetScc(MaskNotZero(low, high));
            return true;
        }
        case kSCselectB64: {
            const Pair a = Operand64(a_n, in), b = Operand64(b_n, in);
            const Id condition = Scc();
            SetPair(d, Sel(condition, a.low, b.low), Sel(condition, a.high, b.high));
            return true;
        }
        default: break;
        }
        const Id a = Operand(a_n, in), b = Operand(b_n, in);
        Id r;
        switch (op) {
        case kSAddU32: r = Add(a, b); SetScc(Cmp(spv::OpULessThan, r, a)); break;
        case kSSubU32: r = Sub(a, b); SetScc(Cmp(spv::OpUGreaterThan, b, a)); break;
        case kSAddcU32: { // with the carry of the add before it (the high half of a 64-bit sum)
            const Id partial = Add(a, b);
            r = Add(partial, Bit(Scc()));
            SetScc(BoolOr(Cmp(spv::OpULessThan, partial, a), Cmp(spv::OpULessThan, r, partial)));
            break;
        }
        case kSSubbU32: { // and with the borrow of the subtraction before it
            const Id partial = Sub(a, b);
            r = Sub(partial, Bit(Scc()));
            SetScc(BoolOr(Cmp(spv::OpUGreaterThan, b, a), Cmp(spv::OpUGreaterThan, r, partial)));
            break;
        }
        case kSAddI32:
            r = Add(a, b);
            SetScc(NotZero(Shr(And(Not(Xor(a, b)), Xor(a, r)), Cu(31))));
            break;
        case kSSubI32:
            r = Sub(a, b);
            SetScc(NotZero(Shr(And(Xor(a, b), Xor(a, r)), Cu(31))));
            break;
        case kSMinI32: r = Sel(Cmp(spv::OpSLessThan, a, b), a, b); SetScc(Cmp(spv::OpIEqual, r, a)); break;
        case kSMinU32: r = Sel(Cmp(spv::OpULessThan, a, b), a, b); SetScc(Cmp(spv::OpIEqual, r, a)); break;
        case kSMaxI32: r = Sel(Cmp(spv::OpSGreaterThan, a, b), a, b); SetScc(Cmp(spv::OpIEqual, r, a)); break;
        case kSMaxU32: r = Sel(Cmp(spv::OpUGreaterThan, a, b), a, b); SetScc(Cmp(spv::OpIEqual, r, a)); break;
        case kSCselectB32: r = Sel(Scc(), a, b); break;
        case kSAndB32: r = And(a, b); SetScc(NotZero(r)); break;
        case kSOrB32: r = Or(a, b); SetScc(NotZero(r)); break;
        case kSXorB32: r = Xor(a, b); SetScc(NotZero(r)); break;
        case kSAndn2B32: r = And(a, Not(b)); SetScc(NotZero(r)); break;
        case kSOrn2B32: r = Or(a, Not(b)); SetScc(NotZero(r)); break;
        case kSLshlB32: r = Shl(a, And(b, Cu(31))); SetScc(NotZero(r)); break;
        case kSLshrB32: r = Shr(a, And(b, Cu(31))); SetScc(NotZero(r)); break;
        case kSAshrI32: r = Sar(a, And(b, Cu(31))); SetScc(NotZero(r)); break;
        case kSBfmB32: r = Shl(Sub(Shl(Cu(1), And(a, Cu(31))), Cu(1)), And(b, Cu(31))); break;
        case kSMulI32: r = Mul(a, b); break;
        case kSBfeU32: {
            const Id offset = And(b, Cu(31)), width = And(Shr(b, Cu(16)), Cu(0x7F));
            const Id mask = Sel(Cmp(spv::OpUGreaterThanEqual, width, Cu(32)), Cu(0xFFFFFFFFu),
                                Sub(Shl(Cu(1), And(width, Cu(31))), Cu(1)));
            r = Sel(Cmp(spv::OpIEqual, width, Cu(0)), Cu(0), And(Shr(a, offset), mask));
            SetScc(NotZero(r));
            break;
        }
        default: return false;
        }
        SetS(d, r);
        return true;
    }

    bool EmitSop1(const Inst& in) {
        using namespace Sop1;
        const u32 op = (in.w0 >> 8) & 0xFF, d = (in.w0 >> 16) & 0x7F, a_n = in.w0 & 0xFF;
        const u64 next = in.address + 4ull * in.words;
        switch (op) {
        case kSMovB32: SetS(d, Operand(a_n, in)); return true;
        case kSMovB64: {
            const Pair a = Operand64(a_n, in);
            SetPair(d, a.low, a.high);
            return true;
        }
        case kSCmovB32: SetS(d, Sel(Scc(), Operand(a_n, in), S(d))); return true;
        case kSNotB32: {
            const Id r = Not(Operand(a_n, in));
            SetS(d, r);
            SetScc(NotZero(S(d)));
            return true;
        }
        case kSNotB64:
        case kSWqmB64: {
            Pair a = Operand64(a_n, in);
            if (op == kSNotB64) {
                a = {Not(a.low), Not(a.high)};
                if ((d & 0x7E) == kVcc) {
                    a = {And(a.low, Cu(1)), Cu(0)};
                }
            } else if (stage_ == Stage::Pixel) {
                // Whole quad mode: a lane runs when any lane of its quad is wanted.
                a = {Bit(AnyLane(a.low)), Cu(0)};
            }
            SetPair(d, a.low, a.high);
            SetScc(MaskNotZero(S(d), S(d + 1)));
            return true;
        }
        case kSSwappcB64:
        case kSGetpcB64:
            SetPair(d, Cu(static_cast<u32>(next)), Cu(static_cast<u32>(next >> 32)));
            uses_address_ = true;
            return true;
        case kSSetpcB64: return true;
        case kSAndSaveexecB64:
        case kSOrSaveexecB64:
        case kSXorSaveexecB64:
        case kSAndn2SaveexecB64:
        case kSOrn2SaveexecB64:
        case kSNandSaveexecB64:
        case kSNorSaveexecB64:
        case kSXnorSaveexecB64: {
            const Id exec = S(kExec);
            const Id a = Operand64(a_n, in).low;
            SetPair(d, exec, S(kExec + 1));
            const Id r = op == kSAndSaveexecB64     ? And(a, exec)
                         : op == kSOrSaveexecB64    ? Or(a, exec)
                         : op == kSXorSaveexecB64   ? Xor(a, exec)
                         : op == kSAndn2SaveexecB64 ? And(a, Not(exec))
                         : op == kSOrn2SaveexecB64  ? Or(a, Not(exec))
                         : op == kSNandSaveexecB64  ? Not(And(a, exec))
                         : op == kSNorSaveexecB64   ? Not(Or(a, exec))
                                                    : Not(Xor(a, exec));
            const Id lane = And(r, Cu(1));
            SetPair(kExec, lane, Cu(0));
            SetScc(AnyLane(lane));
            return true;
        }
        default: return false;
        }
    }

    bool EmitSopc(const Inst& in) {
        using namespace Sopc;
        const u32 op = (in.w0 >> 16) & 0x7F;
        const Id a = Operand(in.w0 & 0xFF, in), b = Operand((in.w0 >> 8) & 0xFF, in);
        switch (op) {
        case kSCmpEqI32:
        case kSCmpEqU32: SetScc(Cmp(spv::OpIEqual, a, b)); return true;
        case kSCmpLgI32:
        case kSCmpLgU32: SetScc(Cmp(spv::OpINotEqual, a, b)); return true;
        case kSCmpGtI32: SetScc(Cmp(spv::OpSGreaterThan, a, b)); return true;
        case kSCmpGeI32: SetScc(Cmp(spv::OpSGreaterThanEqual, a, b)); return true;
        case kSCmpLtI32: SetScc(Cmp(spv::OpSLessThan, a, b)); return true;
        case kSCmpLeI32: SetScc(Cmp(spv::OpSLessThanEqual, a, b)); return true;
        case kSCmpGtU32: SetScc(Cmp(spv::OpUGreaterThan, a, b)); return true;
        case kSCmpGeU32: SetScc(Cmp(spv::OpUGreaterThanEqual, a, b)); return true;
        case kSCmpLtU32: SetScc(Cmp(spv::OpULessThan, a, b)); return true;
        case kSCmpLeU32: SetScc(Cmp(spv::OpULessThanEqual, a, b)); return true;
        case kSBitcmp0B32:
            SetScc(Cmp(spv::OpIEqual, And(Shr(a, And(b, Cu(31))), Cu(1)), Cu(0)));
            return true;
        case kSBitcmp1B32: SetScc(NotZero(And(Shr(a, And(b, Cu(31))), Cu(1)))); return true;
        default: return false;
        }
    }

    bool EmitSopk(const Inst& in) {
        using namespace Sopk;
        const u32 op = (in.w0 >> 23) & 0x1F, d = (in.w0 >> 16) & 0x7F;
        const s32 imm = static_cast<s16>(in.w0 & 0xFFFF);
        const Id simm = Cu(static_cast<u32>(imm)), uimm = Cu(in.w0 & 0xFFFF);
        switch (op) {
        case kSMovkI32: SetS(d, simm); return true;
        case kSCmovkI32: SetS(d, Sel(Scc(), simm, S(d))); return true;
        case kSCmpkEqI32: SetScc(Cmp(spv::OpIEqual, S(d), simm)); return true;
        case kSCmpkLgI32: SetScc(Cmp(spv::OpINotEqual, S(d), simm)); return true;
        case kSCmpkGtI32: SetScc(Cmp(spv::OpSGreaterThan, S(d), simm)); return true;
        case kSCmpkGeI32: SetScc(Cmp(spv::OpSGreaterThanEqual, S(d), simm)); return true;
        case kSCmpkLtI32: SetScc(Cmp(spv::OpSLessThan, S(d), simm)); return true;
        case kSCmpkLeI32: SetScc(Cmp(spv::OpSLessThanEqual, S(d), simm)); return true;
        case kSCmpkEqU32: SetScc(Cmp(spv::OpIEqual, S(d), uimm)); return true;
        case kSCmpkLgU32: SetScc(Cmp(spv::OpINotEqual, S(d), uimm)); return true;
        case kSCmpkGtU32: SetScc(Cmp(spv::OpUGreaterThan, S(d), uimm)); return true;
        case kSCmpkGeU32: SetScc(Cmp(spv::OpUGreaterThanEqual, S(d), uimm)); return true;
        case kSCmpkLtU32: SetScc(Cmp(spv::OpULessThan, S(d), uimm)); return true;
        case kSCmpkLeU32: SetScc(Cmp(spv::OpULessThanEqual, S(d), uimm)); return true;
        case kSAddkI32: SetS(d, Add(S(d), simm)); return true;
        case kSMulkI32: SetS(d, Mul(S(d), simm)); return true;
        default: return false;
        }
    }

    bool EmitSmrd(const Inst& in) {
        using namespace Smrd;
        const u32 w = in.w0;
        const u32 op = (w >> 22) & 0x1F, d = (w >> 15) & 0x7F, base_reg = ((w >> 9) & 0x3F) * 2;
        const bool immediate = ((w >> 8) & 1) != 0;
        const u32 offset = w & 0xFF;
        u32 count;
        bool through_descriptor;
        switch (op) {
        case kSLoadDword: count = 1; through_descriptor = false; break;
        case kSLoadDwordx2: count = 2; through_descriptor = false; break;
        case kSLoadDwordx4: count = 4; through_descriptor = false; break;
        case kSLoadDwordx8: count = 8; through_descriptor = false; break;
        case kSLoadDwordx16: count = 16; through_descriptor = false; break;
        case kSBufferLoadDword: count = 1; through_descriptor = true; break;
        case kSBufferLoadDwordx2: count = 2; through_descriptor = true; break;
        case kSBufferLoadDwordx4: count = 4; through_descriptor = true; break;
        case kSBufferLoadDwordx8: count = 8; through_descriptor = true; break;
        case kSBufferLoadDwordx16: count = 16; through_descriptor = true; break;
        default: return false;
        }
        // Both kinds start at the address in the register's low word: a plain pointer, or the
        // first word of a buffer descriptor.
        Id address = S(base_reg);
        if (!through_descriptor) {
            address = And(address, Cu(0xFFFFFFFCu));
        }
        address = Add(address, immediate       ? Cu(4 * offset)
                               : offset == 255 ? Cu(4 * in.literal) // the literal after it, in words (Decode)
                                               : And(S(offset), Cu(0xFFFFFFFCu)));
        const Id index = Shr(Relative(address), Cu(2));
        Id values[16];
        for (u32 i = 0; i < count; ++i) {
            values[i] = Memory(Add(index, Cu(i)));
        }
        for (u32 i = 0; i < count; ++i) {
            SetS(d + i, values[i]);
        }
        return true;
    }

    bool EmitBufferLoad(const Inst& in) {
        const bool typed = in.format == Format::Mtbuf;
        const u32 w0 = in.w0, w1 = in.w1;
        const u32 op = typed ? (w0 >> 16) & 7 : (w0 >> 18) & 0x7F;
        const u32 vaddr = w1 & 0xFF, vdata = (w1 >> 8) & 0xFF, desc_reg = ((w1 >> 16) & 0x1F) * 4;
        const bool index_enable = ((w0 >> 13) & 1) != 0, offset_enable = ((w0 >> 12) & 1) != 0;
        // With the descriptor's stride and format known when the program is translated they are
        // constants, and the card's compiler keeps only the one conversion that format needs.
        const BufferWords* known = nullptr;
        if (known_buffers_ != nullptr) {
            const auto found = p_.load_buffers.find(in.address);
            if (found != p_.load_buffers.end()) {
                known = &(*known_buffers_)[found->second];
            }
        }
        const Id d1 = known != nullptr ? Cu((*known)[0]) : S(desc_reg + 1);
        const Id d3 = known != nullptr ? Cu((*known)[1]) : S(desc_reg + 3);
        Id address = Add(S(desc_reg), Cu(w0 & 0xFFF));
        Id inside = Cu(w0 & 0xFFF); // bytes from the element's (or the buffer's) start
        const u32 scalar_offset = w1 >> 24;
        if (scalar_offset != 128) { // 128 is the constant zero
            address = Add(address, Operand(scalar_offset, in));
            inside = Add(inside, Operand(scalar_offset, in));
        }
        if (offset_enable) {
            address = Add(address, V(vaddr + (index_enable ? 1 : 0)));
            inside = Add(inside, V(vaddr + (index_enable ? 1 : 0)));
        }
        const Id stride = And(Shr(d1, Cu(16)), Cu(0x3FFF));
        if (index_enable) {
            address = Add(address, Mul(stride, V(vaddr)));
        }
        // The GPU checks every access against the descriptor's third word: the number of
        // elements when the buffer has elements (a stride), else its size in bytes. Beyond it a
        // read gives zero and a write does nothing. Programs count on it: a blend with weight
        // zero may name an element that is not there.
        const Id count = S(desc_reg + 2);
        const Id in_range = m.Op(spv::OpSelect, t_bool_,
                                 {Cmp(spv::OpIEqual, stride, Cu(0)), Cmp(spv::OpULessThan, inside, count),
                                  Cmp(spv::OpULessThan, index_enable ? V(vaddr) : Cu(0), count)});
        const Id offset = Relative(address);
        if (!typed && ((op >= Mubuf::kBufferStoreFormatX && op <= Mubuf::kBufferStoreFormatXyzw) ||
                       op >= Mubuf::kBufferStoreByte)) {
            also_needed_ = in_range;
            const bool known = EmitBufferStore(in, op, offset, d3);
            also_needed_ = 0;
            return known;
        }
        // A byte or a 16-bit value lies at any byte offset: its word is read wherever it starts.
        const auto word_at = [&](u32 n) {
            return Sel(in_range, m.Op(spv::OpFunctionCall, t_uint_, {read_word_, Add(offset, Cu(4 * n))}),
                       Cu(0));
        };
        // Whole words: the GPU ignores the address's two low bits (dword reads are aligned, as
        // the ISA documents say; the legacy build reads them the same way). One load each, much
        // shorter than an unaligned read, which matters: the driver's time to make a pipeline
        // grows faster than the program's size.
        const auto aligned_word = [&](u32 n) {
            return Sel(in_range, Memory(Add(Shr(offset, Cu(2)), Cu(n))), Cu(0));
        };

        u32 formatted = 0, raw_words = 0;
        if (typed) {
            if (op > Mtbuf::kTbufferLoadFormatXyzw) {
                return false;
            }
            formatted = op + 1;
        } else if (op <= Mubuf::kBufferLoadFormatXyzw) {
            formatted = op + 1;
        } else if (op == Mubuf::kBufferLoadDword) {
            raw_words = 1;
        } else if (op == Mubuf::kBufferLoadDwordx2) {
            raw_words = 2;
        } else if (op == Mubuf::kBufferLoadDwordx3) {
            raw_words = 3;
        } else if (op == Mubuf::kBufferLoadDwordx4) {
            raw_words = 4;
        } else if (op == Mubuf::kBufferLoadUbyte) {
            SetV(vdata, And(word_at(0), Cu(0xFF)));
            return true;
        } else if (op == Mubuf::kBufferLoadSbyte) {
            SetV(vdata, Sar(Shl(word_at(0), Cu(24)), Cu(24)));
            return true;
        } else if (op == Mubuf::kBufferLoadUshort) {
            SetV(vdata, And(word_at(0), Cu(0xFFFF)));
            return true;
        } else if (op == Mubuf::kBufferLoadSshort) {
            SetV(vdata, Sar(Shl(word_at(0), Cu(16)), Cu(16)));
            return true;
        } else {
            return false;
        }

        Id values[4];
        if (raw_words != 0) {
            for (u32 i = 0; i < raw_words; ++i) {
                values[i] = aligned_word(i);
            }
            for (u32 i = 0; i < raw_words; ++i) {
                SetV(vdata + i, values[i]);
            }
            return true;
        }
        const Id data_format = typed ? Cu((w0 >> 19) & 0xF) : And(Shr(d3, Cu(15)), Cu(0xF));
        const Id number_format = typed ? Cu((w0 >> 23) & 7) : And(Shr(d3, Cu(12)), Cu(7));
        const Id element = m.Op(spv::OpFunctionCall, t_uvec4_,
                                {load_element_, offset, data_format, number_format});
        const Id integer = BoolOr(Cmp(spv::OpIEqual, number_format, Cu(4)),
                                  Cmp(spv::OpIEqual, number_format, Cu(5)));
        const Id one = Sel(integer, Cu(1), Cu(std::bit_cast<u32>(1.0f)));
        for (u32 i = 0; i < formatted; ++i) {
            const Id select = And(Shr(d3, Cu(3 * i)), Cu(7));
            const Id component = m.Op(spv::OpVectorExtractDynamic, t_uint_,
                                      {element, And(Sub(select, Cu(4)), Cu(3))});
            values[i] = Sel(in_range,
                            Sel(Cmp(spv::OpUGreaterThanEqual, select, Cu(4)), component,
                                Sel(Cmp(spv::OpIEqual, select, Cu(1)), one, Cu(0))),
                            Cu(0));
        }
        for (u32 i = 0; i < formatted; ++i) {
            SetV(vdata + i, values[i]);
        }
        return true;
    }

    // A 16-bit field of a packed colour export as a float's bits.
    Id UnpackColour(Id field, u32 format) {
        const auto sign_extended = [&] { return AsI(Sar(Shl(field, Cu(16)), Cu(16))); };
        switch (format) {
        case 5: // 16-bit unsigned normalised
            return AsU(FBin(spv::OpFDiv, m.Op(spv::OpConvertUToF, t_float_, {field}), Cf(65535.0f)));
        case 6: // 16-bit signed normalised
            return AsU(m.Ext(GLSLstd450NMax, t_float_,
                             {FBin(spv::OpFDiv, m.Op(spv::OpConvertSToF, t_float_, {sign_extended()}),
                                   Cf(32767.0f)),
                              Cf(-1.0f)}));
        case 7: return AsU(m.Op(spv::OpConvertUToF, t_float_, {field}));
        case 8: return AsU(m.Op(spv::OpConvertSToF, t_float_, {sign_extended()}));
        default: // 16-bit floats
            return AsU(m.Op(spv::OpCompositeExtract, t_float_,
                            {m.Ext(GLSLstd450UnpackHalf2x16, t_vec2_, {field}), 0}));
        }
    }

    bool EmitExport(const Inst& in) {
        const u32 target = (in.w0 >> 4) & 0x3F, enable = in.w0 & 0xF;
        const bool packed = ((in.w0 >> 10) & 1) != 0;
        if (stage_ == Stage::Pixel) {
            if (target >= 8) {
                // Depth, stencil and coverage written by the program: the depth (first register)
                // is used, the other two are not yet.
                if (target == 8 && (enable & 1) != 0) {
                    if (depth_ == 0) {
                        depth_ = m.Local(t_uint_, Cu(0));
                    }
                    Id value = V(in.w1 & 0xFF);
                    if (exec_dynamic_) {
                        value = Sel(Active(), value, m.Load(t_uint_, depth_));
                    }
                    m.Store(depth_, value);
                }
                return true;
            }
            if ((targets_ & (1u << target)) == 0) {
                targets_ |= 1u << target;
                for (u32 i = 0; i < 4; ++i) {
                    target_[target][i] = m.Local(t_uint_, Cu(0));
                }
            }
            const u32 format = (setup_->export_formats >> (4 * target)) & 0xF;
            for (u32 i = 0; i < 4; ++i) {
                if (((enable >> i) & 1) == 0) {
                    continue;
                }
                Id value;
                if (packed) { // two 16-bit values a register: x and y in the first, z and w in the second
                    const Id pair = V((in.w1 >> (8 * (i / 2))) & 0xFF);
                    value = UnpackColour(And(Shr(pair, Cu(16 * (i & 1))), Cu(0xFFFF)), format);
                } else {
                    value = V((in.w1 >> (8 * i)) & 0xFF);
                }
                if (exec_dynamic_) {
                    value = Sel(Active(), value, m.Load(t_uint_, target_[target][i]));
                }
                m.Store(target_[target][i], value);
            }
            if (exec_dynamic_) { // a lane that is off when the colour is written draws nothing
                if (discarded_ == 0) {
                    discarded_ = m.Local(t_bool_, m.ConstBool(false));
                }
                m.Store(discarded_, BoolNot(Active()));
            }
            return true;
        }
        Id* slot = nullptr;
        if (target == kExportPosition0) {
            slot = position_;
        } else if (target >= kExportParameter0 && target < kExportParameter0 + 32) {
            const u32 n = target - kExportParameter0;
            if ((parameters_ & (1u << n)) == 0) {
                parameters_ |= 1u << n;
                for (u32 i = 0; i < 4; ++i) {
                    parameter_[n][i] = m.Local(t_uint_, Cu(0));
                }
            }
            slot = parameter_[n];
        } else {
            return true; // the other position slots (point size, clip distances): not used yet
        }
        if (packed) {
            return false;
        }
        for (u32 i = 0; i < 4; ++i) {
            if (((enable >> i) & 1) == 0) {
                continue;
            }
            Id value = V((in.w1 >> (8 * i)) & 0xFF);
            if (exec_dynamic_) {
                value = Sel(Active(), value, m.Load(t_uint_, slot[i]));
            }
            m.Store(slot[i], value);
        }
        return true;
    }

    // An interpolated attribute. The GPU does it in two instructions (one per barycentric
    // weight) into the same register; here the second one delivers the finished value.
    bool EmitInterp(const Inst& in) {
        const u32 op = (in.w0 >> 16) & 3, d = (in.w0 >> 18) & 0xFF;
        const u32 attribute = (in.w0 >> 10) & 0x3F, channel = (in.w0 >> 8) & 3;
        if (stage_ != Stage::Pixel || op > Vintrp::kVInterpMovF32 || attribute >= 32) {
            return false;
        }
        if (op == Vintrp::kVInterpP1F32) {
            // The weights it names say how the attribute goes across the triangle: straight in
            // 3D (the usual way) or straight on the screen (LinearWeights).
            if (LinearWeights(in.w0 & 0xFF)) {
                linear_attributes_ |= 1u << attribute;
            }
            return true;
        }
        const u32 control = setup_->input_control[attribute];
        if ((control & 0x20) != 0) { // a constant instead of a vertex parameter
            const u32 choice = (control >> 8) & 3;
            const float constant = channel == 3 ? ((choice & 1) != 0 ? 1.0f : 0.0f) : (choice >= 2 ? 1.0f : 0.0f);
            SetV(d, Cu(std::bit_cast<u32>(constant)));
            return true;
        }
        const u32 location = control & 0x1F;
        if (input_[location] == 0) {
            input_[location] = m.Global(t_vec4_, spv::StorageClassInput);
            m.Decorate(input_[location], spv::DecorationLocation, {location});
            if (((control >> 10) & 1) != 0 || op == Vintrp::kVInterpMovF32) {
                m.Decorate(input_[location], spv::DecorationFlat);
            } else if (((linear_attributes_ >> attribute) & 1) != 0 && setup_->linear_attributes != 0) {
                m.Decorate(input_[location], spv::DecorationNoPerspective);
            }
        }
        SetV(d, AsU(m.Op(spv::OpCompositeExtract, t_float_, {m.Load(t_vec4_, input_[location]), channel})));
        attribute_held_[d & 255] = true;
        return true;
    }

    // Whether a register the program starts with holds interpolation weights that are straight
    // on the screen (the "linear" ones of SPI_PS_INPUT_ENA, bits 4 to 6) and not in 3D: a program
    // asks for them for values its vertex program already divided by w, such as a place on the
    // screen. Interpolated the usual way such a value bends across a large slanted triangle (a
    // sheet of mist over the water then tests its depth against the wrong pixel).
    bool LinearWeights(u32 source) const {
        static constexpr u8 kRegisters[16] = {2, 2, 2, 3, 2, 2, 2, 1, 1, 1, 1, 1, 1, 1, 1, 1};
        u32 reg = 0;
        for (u32 bit = 0; bit < 16; ++bit) {
            if (((setup_->input_layout >> bit) & 1) == 0) {
                continue;
            }
            if (source >= reg && source < reg + kRegisters[bit]) {
                return bit >= 4 && bit <= 6;
            }
            reg += kRegisters[bit];
        }
        return false;
    }

    // The operand of a float-to-integer conversion that reads an interpolated attribute as it came.
    // The PS4's GPU interpolates as P0 + (P1 - P0) * i + (P2 - P0) * j, so a value that is the same
    // at the three corners (a record number a vertex program hands over as a float) arrives exact.
    // The card interpolates another way and may deliver 123.99999 for 124; cut to an integer, that
    // names the record before (the lighting of another object: seen as flicker). So a value within
    // a few thousandths of a percent of a whole number becomes that whole number first.
    Id WholeIfAttribute(Id value) {
        const bool held = conversion_source_ < 256 && attribute_held_[conversion_source_];
        if (stage_ != Stage::Pixel || setup_ == nullptr || setup_->whole_attributes == 0 || !held) {
            return value;
        }
        const Id f = AsF(value);
        const Id whole = FloatExt(GLSLstd450Round, f);
        const Id away = FloatExt(GLSLstd450FAbs, FBin(spv::OpFSub, f, whole));
        const Id size = m.Ext(GLSLstd450NMax, t_float_, {FloatExt(GLSLstd450FAbs, f), Cf(1.0f)});
        const Id near = Cmp(spv::OpFOrdLessThanEqual, away, FBin(spv::OpFMul, size, Cf(1.0f / 4096.0f)));
        return Sel(near, AsU(whole), value);
    }

    Id PushedWord(u32 member, u32 index) {
        return m.Load(t_uint_, m.Op(spv::OpAccessChain, constant_pointer_, {constants_, Cu(member), Cu(index)}));
    }

    // From a texture's slot word (its slot in the low 16 bits): 2 when the card holds the picture at
    // four times the game's size (kSlotFourTimes), else 0; the bits a size or a pixel's place moves.
    Id FourTimesShift(Id slot_word) {
        static_assert(kSlotFourTimes == 1u << 15);
        return Shl(And(Shr(slot_word, Cu(15)), Cu(1)), Cu(1));
    }

    // A texture read. The operations come in families (GPU numbering): 0 and 1 read one pixel by
    // its number; 32..63 are filtered reads and 64..95 reads of the four pixels around a place,
    // each in groups of eight: plain, with a level clamp, with slopes, with both, with a level,
    // with a level bias, bias and clamp, level zero; the second eight of sixteen compare with a
    // reference value, and the upper half of each family takes pixel offsets. The address
    // registers hold, in this order: offsets, bias, reference, slopes, coordinates, level.
    // Texture reads in vertex programs, and of textures that are not on the card, give zero.
    bool EmitImage(const Inst& in) {
        const u32 op = (in.w0 >> 18) & 0x7F, mask = (in.w0 >> 8) & 0xF;
        const u32 vaddr = in.w1 & 0xFF, vdata = (in.w1 >> 8) & 0xFF;
        const auto site = p_.sites.find(in.address);
        const s32 texture = site != p_.sites.end() ? site->second.texture : -1;
        const s32 sampler = site != p_.sites.end() ? site->second.sampler : -1;
        enum class Read { Load, Sample, Gather, Size } read;
        u32 variant = 0;
        bool compare = false, offset = false;
        if (op == Mimg::kImageLoad || op == Mimg::kImageLoadMip) {
            read = Read::Load;
        } else if (op >= Mimg::kImageSample && op <= Mimg::kImageSampleCLzO) {
            read = Read::Sample;
            variant = (op - Mimg::kImageSample) & 7;
            compare = ((op - Mimg::kImageSample) & 8) != 0;
            offset = op >= Mimg::kImageSampleO;
        } else if (op >= Mimg::kImageGather4 && op <= Mimg::kImageGather4CLzO) {
            read = Read::Gather;
            variant = (op - Mimg::kImageGather4) & 7;
            compare = ((op - Mimg::kImageGather4) & 8) != 0;
            offset = op >= Mimg::kImageGather4O;
        } else if (op == Mimg::kImageGetResinfo) {
            read = Read::Size;
        } else if (op == Mimg::kImageStore || op == Mimg::kImageStoreMip) {
            return EmitImageStore(in, texture);
        } else {
            return false;
        }
        const u8 kind = kinds_ != nullptr && texture >= 0 ? kinds_[texture] : kTextureNone;
        const bool filtered = read == Read::Sample || read == Read::Gather;
        Id values[4] = {};
        u32 count = 0;
        const auto from_vector = [&](Id texel, bool is_float, u32 components) {
            for (u32 i = 0; i < 4; ++i) {
                if (((components >> i) & 1) != 0) {
                    values[count++] = is_float ? AsU(m.Op(spv::OpCompositeExtract, t_float_, {texel, i}))
                                               : m.Op(spv::OpCompositeExtract, t_uint_, {texel, i});
                }
            }
        };
        const bool vertex = stage_ == Stage::Vertex; // its slots are in the pushed words' last member
        if (kind == kTextureNone || (filtered && sampler < 0) ||
            (vertex && (texture >= static_cast<s32>(kMaxVertexTextures) ||
                        sampler >= static_cast<s32>(kMaxVertexSamplers))) ||
            (kind == kTextureUint && read != Read::Load)) {
            reads_textures_ = true;
            for (u32 i = 0; i < 4; ++i) {
                if (((mask >> i) & 1) != 0 || read == Read::Gather) {
                    values[count++] = Cu(0);
                }
            }
        } else {
            const bool integer = kind == kTextureUint, volume = kind == kTexture3D;
            const Id slot_word = Shr(PushedWord(vertex ? 6 : 4, static_cast<u32>(texture) / 2), Cu(16 * (texture & 1)));
            const Id slot = And(slot_word, Cu(kSlotFourTimes - 1));
            // Only a plain two-dimensional texture may be held at four times its size (FourTimesShift).
            const bool may_be_larger = kind == kTexture2D;
            const Id type = integer ? integer_image_type_ : volume ? volume_image_type_ : image_type_;
            const Id image = m.Load(
                type, m.Op(spv::OpAccessChain, m.Pointer(spv::StorageClassUniformConstant, type),
                           {integer ? integer_textures_ : volume ? volume_textures_ : textures_, slot}));
            const Id t_vec3 = m.Vector(t_float_, 3), t_ivec3 = m.Vector(t_int_, 3);
            // Registers a place takes, and how many of them a slope has.
            const bool line_layers = kind == kTexture1DArray; // registers: x, layer
            const u32 given =
                kind == kTexture1D ? 1 : kind == kTextureArray || kind == kTextureCube || volume ? 3 : 2;
            const u32 sloped = kind == kTexture1D || line_layers ? 1 : 2;
            u32 next = vaddr;
            const Id offsets = offset ? V(next++) : 0;
            const Id bias = filtered && (variant == 5 || variant == 6) ? AsF(V(next++)) : 0;
            const Id reference = compare ? AsF(V(next++)) : 0;
            Id slopes[2] = {};
            if (read == Read::Sample && (variant == 2 || variant == 3)) {
                for (Id& slope : slopes) {
                    slope = m.Op(spv::OpCompositeConstruct, t_vec2_,
                                 {AsF(V(next)), sloped == 2 ? AsF(V(next + 1)) : Cf(0.0f)});
                    next += kind == kTextureCube ? 3 : sloped;
                }
            }
            if (read == Read::Load) {
                const Id layer = given == 3 ? AsI(V(next + 2)) : line_layers ? AsI(V(next + 1)) : m.ConstI(0);
                // A line texture (given 1, or a line with layers) has no y: it is 0, whatever the next
                // register holds (taking it there turned roads white and soil black: owner, 21/11/2026).
                const bool has_y = given >= 2 && !line_layers;
                Id x = 0, y = 0;
                if (may_be_larger) { // a pixel of the game's: the card's one just past the middle of its 4x4
                    const Id shift = FourTimesShift(slot_word);
                    const Id middle = Shr(shift, Cu(1));
                    x = AsI(Or(Shl(V(next), shift), middle));
                    y = has_y ? AsI(Or(Shl(V(next + 1), shift), middle)) : m.ConstI(0);
                } else {
                    x = AsI(V(next));
                    y = has_y ? AsI(V(next + 1)) : m.ConstI(0);
                }
                const Id where = m.Op(spv::OpCompositeConstruct, t_ivec3, {x, y, layer});
                const Id level = op == Mimg::kImageLoadMip ? AsI(V(next + given)) : m.ConstI(0);
                const Id texel = m.Op(spv::OpImageFetch, integer ? t_uvec4_ : t_vec4_,
                                      {image, where, spv::ImageOperandsLodMask, level});
                from_vector(texel, !integer, mask);
            } else if (read == Read::Size) {
                m.Capability(spv::CapabilityImageQuery);
                const Id size = m.Op(spv::OpImageQuerySizeLod, t_ivec3, {image, AsI(V(vaddr))});
                const Id levels = m.Op(spv::OpImageQueryLevels, t_int_, {image});
                const Id shift = may_be_larger ? FourTimesShift(slot_word) : 0;
                for (u32 i = 0; i < 4; ++i) {
                    if (((mask >> i) & 1) != 0) {
                        const Id value = AsU(i == 3 ? levels : m.Op(spv::OpCompositeExtract, t_int_, {size, i}));
                        values[count++] = shift != 0 && i < 2 ? Shr(value, shift) : value; // the game's width and height
                    }
                }
            } else {
                const Id sampler_slot = And(Shr(PushedWord(vertex ? 6 : 5, (vertex ? 2 : 0) + static_cast<u32>(sampler) / 4),
                                                Cu(8 * (sampler & 3))),
                                            Cu(0xFF));
                const Id object = m.Load(sampler_type_,
                                         m.Op(spv::OpAccessChain,
                                              m.Pointer(spv::StorageClassUniformConstant, sampler_type_),
                                              {samplers_, sampler_slot}));
                const Id sampled = m.Op(spv::OpSampledImage,
                                        volume ? volume_sampled_type_ : sampled_image_type_, {image, object});
                Id x = AsF(V(next));
                Id y = given >= 2 && !line_layers ? AsF(V(next + 1)) : Cf(0.0f);
                Id layer = given == 3 ? AsF(V(next + 2)) : line_layers ? AsF(V(next + 1)) : Cf(0.0f);
                if (kind == kTextureCube) {
                    x = FBin(spv::OpFSub, x, Cf(1.0f));
                    y = FBin(spv::OpFSub, y, Cf(1.0f));
                    // An array of cubes (CubeArrayLayer): 8 * cube + face becomes 6 * cube + face.
                    const Id cube = FloatExt(GLSLstd450Floor, FBin(spv::OpFMul, layer, Cf(0.125f)));
                    layer = FBin(spv::OpFSub, layer, FBin(spv::OpFMul, cube, Cf(2.0f)));
                }
                next += given;
                if (offset) { // whole pixels, six signed bits each: x from bit 0, y from bit 8
                    m.Capability(spv::CapabilityImageQuery);
                    const Id size = m.Op(spv::OpImageQuerySizeLod, t_ivec3, {image, m.ConstI(0)});
                    const Id shift = may_be_larger ? FourTimesShift(slot_word) : 0; // the game's pixels
                    const auto shifted = [&](Id coordinate, u32 bit, u32 axis) {
                        const Id pixels = m.Op(spv::OpConvertSToF, t_float_,
                                               {AsI(Sar(Shl(offsets, Cu(26 - bit)), Cu(26)))});
                        Id texels = m.Op(spv::OpCompositeExtract, t_int_, {size, axis});
                        if (shift != 0) {
                            texels = AsI(Shr(AsU(texels), shift));
                        }
                        const Id extent = m.Op(spv::OpConvertSToF, t_float_, {texels});
                        return FBin(spv::OpFAdd, coordinate, FBin(spv::OpFDiv, pixels, extent));
                    };
                    x = shifted(x, 0, 0);
                    y = shifted(y, 8, 1);
                }
                const Id place = m.Op(spv::OpCompositeConstruct, t_vec3, {x, y, layer});
                if (read == Read::Gather && compare) {
                    // The four texels around the place, each compared with the reference: 1 or 0.
                    const Id texel = m.Op(spv::OpImageDrefGather, t_vec4_, {sampled, place, reference});
                    from_vector(texel, true, 0xF);
                } else if (read == Read::Gather) {
                    u32 component = 0;
                    while (component < 3 && ((mask >> component) & 1) == 0) {
                        ++component;
                    }
                    const Id texel = m.Op(spv::OpImageGather, t_vec4_, {sampled, place, m.ConstI(static_cast<s32>(component))});
                    from_vector(texel, true, 0xF);
                } else {
                    std::vector<u32> operands = {sampled, place};
                    if (compare) {
                        operands.push_back(reference);
                    }
                    u32 extras = 0;
                    std::vector<u32> extra;
                    const bool level_given = variant == 4 || variant == 7;
                    if (bias != 0 && stage_ == Stage::Pixel) {
                        extras |= spv::ImageOperandsBiasMask;
                        extra.push_back(bias);
                    }
                    if (level_given || (stage_ != Stage::Pixel && slopes[0] == 0)) {
                        extras |= spv::ImageOperandsLodMask;
                        extra.push_back(variant == 4 ? AsF(V(next)) : Cf(0.0f));
                    } else if (slopes[0] != 0) {
                        extras |= spv::ImageOperandsGradMask;
                        extra.push_back(slopes[0]);
                        extra.push_back(slopes[1]);
                    }
                    if (extras != 0) {
                        operands.push_back(extras);
                        operands.insert(operands.end(), extra.begin(), extra.end());
                    }
                    const bool explicit_level = (extras & (spv::ImageOperandsLodMask | spv::ImageOperandsGradMask)) != 0;
                    if (compare) {
                        const Id lit = m.Op(explicit_level ? spv::OpImageSampleDrefExplicitLod
                                                           : spv::OpImageSampleDrefImplicitLod,
                                            t_float_, operands);
                        for (u32 i = 0; i < 4; ++i) {
                            if (((mask >> i) & 1) != 0) {
                                values[count++] = AsU(lit);
                            }
                        }
                    } else {
                        Id texel = m.Op(explicit_level ? spv::OpImageSampleExplicitLod
                                                       : spv::OpImageSampleImplicitLod,
                                        t_vec4_, operands);
                        if (setup_ != nullptr && sampler >= 0 && ((setup_->sampler_degamma >> sampler) & 1) != 0) {
                            // The sampler asks for sRGB to linear. The GPU does it texel by texel
                            // before filtering; here it is done on the filtered colour.
                            Id parts[4];
                            for (u32 i = 0; i < 3; ++i) {
                                const Id c = m.Op(spv::OpCompositeExtract, t_float_, {texel, i});
                                const Id low = FBin(spv::OpFDiv, c, Cf(12.92f));
                                const Id high = m.Ext(GLSLstd450Pow, t_float_,
                                                      {FBin(spv::OpFDiv, FBin(spv::OpFAdd, c, Cf(0.055f)), Cf(1.055f)),
                                                       Cf(2.4f)});
                                parts[i] = m.Op(spv::OpSelect, t_float_,
                                                {m.Op(spv::OpFOrdLessThanEqual, t_bool_, {c, Cf(0.04045f)}), low, high});
                            }
                            parts[3] = m.Op(spv::OpCompositeExtract, t_float_, {texel, 3});
                            texel = m.Op(spv::OpCompositeConstruct, t_vec4_, {parts[0], parts[1], parts[2], parts[3]});
                        }
                        from_vector(texel, true, mask);
                    }
                }
            }
        }
        for (u32 i = 0; i < count; ++i) {
            SetV(vdata + i, values[i]);
        }
        return true;
    }

    // Runs `body` for a lane that is on. The registers `body` uses have to be read before the
    // call, and what it computes cannot be used after it (it sits in a branch of its own).
    template <typename Body>
    void WhenActive(Body body, bool store = false) {
        Id needed = also_needed_;
        if (store && stage_ == Stage::Pixel) {
            if (helper_invocation_ == 0) {
                helper_invocation_ = m.Global(t_bool_, spv::StorageClassInput);
                m.Decorate(helper_invocation_, spv::DecorationBuiltIn, {spv::BuiltInHelperInvocation});
            }
            const Id covered = m.Op(spv::OpLogicalNot, t_bool_, {m.Load(t_bool_, helper_invocation_)});
            needed = needed != 0 ? BoolAnd(needed, covered) : covered;
        }
        if (!exec_dynamic_ && needed == 0) {
            body();
            return;
        }
        const Id then = m.NewId(), after = m.NewId();
        const Id active = !exec_dynamic_ ? needed : needed != 0 ? BoolAnd(Active(), needed) : Active();
        const std::map<Id, Id> views = float_view_;
        m.Do(spv::OpSelectionMerge, {after, 0});
        m.Do(spv::OpBranchConditional, {active, then, after});
        m.Label(then);
        body();
        m.Do(spv::OpBranch, {after});
        m.Label(after);
        float_view_ = views;
    }

    // A write to a texture: the place in the address registers (x, y, layer), the colour in the
    // data registers. The program's n-th written texture is element n of the `written` array.
    bool EmitImageStore(const Inst& in, s32 texture) {
        const u32 mask = (in.w0 >> 8) & 0xF, vaddr = in.w1 & 0xFF, vdata = (in.w1 >> 8) & 0xFF;
        const u8 kind = kinds_ != nullptr && texture >= 0 ? kinds_[texture] : kTextureNone;
        const bool fragment_store = stage_ == Stage::Pixel && setup_->pixel_stores;
        if (fragment_store && (kind != kTexture2D || mask != 0xF || ((in.w0 >> 18) & 0x7F) != Mimg::kImageStore)) {
            return false; // fragment writes currently cover whole texels of a base-level 2D view
        }
        if ((!fragment_store && stage_ != Stage::Compute) || kind == kTextureNone || kind == kTextureUint) {
            reads_textures_ = true;
            return true;
        }
        u32 slot = 0;
        while (slot < stored_.size() && stored_[slot] != texture) {
            ++slot;
        }
        if (slot == stored_.size()) {
            if (slot == kStorageSlots) {
                return false;
            }
            stored_.push_back(static_cast<u8>(texture));
        }
        if (written_ == 0) {
            m.Capability(spv::CapabilityStorageImageWriteWithoutFormat);
            written_type_ = m.Type(spv::OpTypeImage, {t_float_, spv::Dim2D, 0, 1, 0, 2, spv::ImageFormatUnknown});
            written_ = m.Global(m.Array(written_type_, kStorageSlots), spv::StorageClassUniformConstant);
            m.Decorate(written_, spv::DecorationDescriptorSet, {2});
            m.Decorate(written_, spv::DecorationBinding, {0});
            m.Decorate(written_, spv::DecorationNonReadable);
        }
        const bool layered = kind == kTextureArray || kind == kTextureCube;
        const Id where = m.Op(spv::OpCompositeConstruct, m.Vector(t_int_, 3),
                              {AsI(V(vaddr)), AsI(V(vaddr + 1)), layered ? AsI(V(vaddr + 2)) : m.ConstI(0)});
        Id parts[4];
        u32 next = 0;
        for (u32 i = 0; i < 4; ++i) {
            parts[i] = ((mask >> i) & 1) != 0 ? AsF(V(vdata + next++)) : Cf(0.0f);
        }
        if (compute_ != nullptr && compute_->debug_at != 0) {
            // gpu_debug_cs: the caught registers instead, as log2(1 + |x|) with x's sign, and 4096
            // as the fourth value to tell the written pixels from the others.
            for (u32 i = 0; i < 3; ++i) {
                // (gpu_debug_int, register number + 256: the caught words as whole numbers, not float bits.)
                const Id caught = m.Load(t_uint_, DebugValue(i));
                const Id x = compute_->debug_register > 256 ? m.Op(spv::OpConvertUToF, t_float_, {caught}) : AsF(caught);
                const Id size = FloatExt(GLSLstd450Log2, FBin(spv::OpFAdd, FloatExt(GLSLstd450FAbs, x), Cf(1.0f)));
                parts[i] = m.Op(spv::OpSelect, t_float_, {Cmp(spv::OpFOrdLessThan, x, Cf(0.0f)),
                                                          m.Op(spv::OpFNegate, t_float_, {size}), size});
            }
            parts[3] = Cf(4096.0f);
        }
        const Id colour = m.Op(spv::OpCompositeConstruct, t_vec4_, {parts[0], parts[1], parts[2], parts[3]});
        WhenActive([&] {
            const Id image = m.Load(written_type_,
                                    m.Op(spv::OpAccessChain,
                                         m.Pointer(spv::StorageClassUniformConstant, written_type_),
                                         {written_, Cu(slot)}));
            m.Do(spv::OpImageWrite, {image, where, colour});
        }, true);
        return true;
    }

    // Reading and writing one lane of a vector register by its number. Programs use it to park
    // scalar registers in the lanes of a vector register they keep for that; with one lane
    // modelled, each (register, lane) pair is a variable of its own. Only lanes given as
    // constants are known.
    bool EmitLane(bool write, u32 d, u32 source, u32 lane_code, const Inst& in) {
        if (lane_code < 128 || lane_code > 191) {
            return false;
        }
        const u32 lane = lane_code - 128;
        const auto slot = [&](u32 vector_register) {
            Id& variable = lane_slots_[(vector_register << 8) | lane];
            if (variable == 0) {
                variable = m.Local(t_uint_, Cu(0));
            }
            return variable;
        };
        if (write) {
            m.Store(slot(d), Operand(source, in));
            return true;
        }
        if (source < 256) {
            return false;
        }
        SetS(d, m.Load(t_uint_, slot(source - 256)));
        return true;
    }

    // The memory the threads of a group share: words addressed by byte offsets. Vertex and pixel
    // programs use it only to keep values that do not fit in their registers, each lane in its own
    // place (found with v_mbcnt, which answers lane 0 outside compute programs): with one lane
    // modelled, that place is the invocation's own memory (1024 words; spills seen at offsets
    // up to 0x300).
    Id SharedPointer(Id byte_offset, u32 extra_words) {
        const spv::StorageClass storage =
            stage_ == Stage::Compute ? spv::StorageClassWorkgroup : spv::StorageClassPrivate;
        if (shared_ == 0) {
            shared_words_ = stage_ != Stage::Compute                                  ? 1024
                            : compute_ != nullptr && compute_->shared_words != 0 ? compute_->shared_words
                                                                                   : 8192;
            shared_ = m.Global(m.Array(t_uint_, shared_words_), storage);
        }
        const Id index = m.Ext(GLSLstd450UMin, t_uint_,
                               {Add(Shr(byte_offset, Cu(2)), Cu(extra_words)), Cu(shared_words_ - 1)});
        return m.Op(spv::OpAccessChain, m.Pointer(storage, t_uint_), {shared_, index});
    }

    // The GPU's global store: a small memory every program sees, where the game keeps the
    // counters of the buffers programs append to (descriptor set 0, binding 1).
    Id GlobalStorePointer(Id byte_offset) {
        if (global_store_ == 0) {
            const Id words = m.Array(t_uint_, kGlobalStoreWords);
            m.Decorate(words, spv::DecorationArrayStride, {4});
            const Id type = m.Struct({words});
            m.Decorate(type, spv::DecorationBlock);
            m.MemberDecorate(type, 0, spv::DecorationOffset, {0});
            global_store_ = m.Global(type, spv::StorageClassStorageBuffer);
            m.Decorate(global_store_, spv::DecorationDescriptorSet, {0});
            m.Decorate(global_store_, spv::DecorationBinding, {1});
        }
        const Id index = m.Ext(GLSLstd450UMin, t_uint_, {Shr(byte_offset, Cu(2)), Cu(kGlobalStoreWords - 1)});
        return m.Op(spv::OpAccessChain, memory_word_pointer_, {global_store_, Cu(0), index});
    }

    // The atomic operation both kinds of memory know by these names, on `pointer`.
    Id Atomic(spv::Op op, Id pointer, Id value) {
        return m.Op(op, t_uint_, {pointer, Cu(1), Cu(0), value}); // scope: device; no ordering asked
    }

    // The pixel's place on the screen, as the card gives it (one input for the whole program).
    Id FragCoordInput() {
        if (frag_coord_ == 0) {
            frag_coord_ = m.Global(t_vec4_, spv::StorageClassInput);
            m.Decorate(frag_coord_, spv::DecorationBuiltIn, {spv::BuiltInFragCoord});
        }
        return frag_coord_;
    }

    // ds_swizzle_b32 in its mode by fours: every lane takes the register of another lane of its
    // group of four, named two bits a lane by the low byte of the offset. In a pixel program the
    // four are the pixels of a quad (lane = x & 1, plus 2 for the lower row), and this is how the
    // game's compiler writes screen-space derivatives: the value of the pixel at the right minus
    // the one at the left, the lower minus the upper. The card gives no other pixel's value, but
    // it gives the differences across the quad, so the neighbour's value is this pixel's plus or
    // minus the difference: first along the row, then (of that) along the column. A value taken
    // from the pixel itself stays exact; a neighbour's is right to the last bit or the one before,
    // which a derivative does not notice. Register contents that are not float numbers would
    // not survive this; the programs seen swizzle only what they then subtract.
    bool EmitSwizzle(const Inst& in) {
        if (stage_ != Stage::Pixel || (in.w0 & 0xFF00) != 0x8000) {
            return false; // the modes by bit masks and by rotation: not seen
        }
        const u32 pattern = in.w0 & 0xFF, source = in.w1 & 0xFF, dst = in.w1 >> 24;
        const Id coordinate = m.Load(t_vec4_, FragCoordInput());
        const auto odd = [&](u32 component) {
            const Id place = m.Op(spv::OpCompositeExtract, t_float_, {coordinate, component});
            return And(m.Op(spv::OpConvertFToU, t_uint_, {place}), Cu(1));
        };
        const Id column = odd(0), row = odd(1);
        const Id lane = Or(column, Shl(row, Cu(1)));
        const Id from = And(Shr(Cu(pattern), Shl(lane, Cu(1))), Cu(3));
        const Id from_column = And(from, Cu(1)), from_row = Shr(from, Cu(1));
        const auto moved = [&](Id value, Id slope, Id mine, Id theirs) {
            const Id other = m.Op(spv::OpSelect, t_float_,
                                  {Cmp(spv::OpUGreaterThan, theirs, mine), FBin(spv::OpFAdd, value, slope),
                                   FBin(spv::OpFSub, value, slope)});
            return m.Op(spv::OpSelect, t_float_, {Cmp(spv::OpIEqual, theirs, mine), value, other});
        };
        const Id value = AsF(V(source));
        const Id along = moved(value, m.Op(spv::OpDPdxFine, t_float_, {value}), column, from_column);
        SetV(dst, AsU(moved(along, m.Op(spv::OpDPdyFine, t_float_, {along}), row, from_row)));
        return true;
    }

    // Instructions on the group's shared memory. The two-place forms count their offsets in
    // words; the others have one 16-bit offset in bytes.
    bool EmitShared(const Inst& in) {
        using namespace Ds;
        const u32 op = (in.w0 >> 18) & 0xFF, offset0 = in.w0 & 0xFF, offset1 = (in.w0 >> 8) & 0xFF;
        const bool gds = ((in.w0 >> 17) & 1) != 0;
        if (gds && stage_ != Stage::Compute &&
            !(stage_ == Stage::Pixel && setup_->pixel_stores && op == kDsAppend)) {
            return false;
        }
        const u32 addr = in.w1 & 0xFF, data0 = (in.w1 >> 8) & 0xFF, data1 = (in.w1 >> 16) & 0xFF;
        const u32 dst = in.w1 >> 24;
        if (op == kDsSwizzleB32) {
            return EmitSwizzle(in); // no memory at all: lanes hand registers to one another
        }
        if (gds) {
            // The global store. Append and consume count the lanes that are active (here: one) in
            // or out of a counter and hand back what it held before; the upper half of M0 says
            // where the counters start and the instruction which one it is.
            if (op != kDsAppend && op != kDsConsume) {
                return false;
            }
            const Id where = Add(Shr(S(kM0), Cu(16)), Cu(in.w0 & 0xFFFF));
            const Id before = m.Local(t_uint_, Cu(0));
            WhenActive([&] {
                m.Store(before, Atomic(op == kDsAppend ? spv::OpAtomicIAdd : spv::OpAtomicISub,
                                       GlobalStorePointer(where), Cu(1)));
            }, true);
            SetV(dst, m.Load(t_uint_, before));
            return true;
        }
        const Id base = V(addr);
        const Id at = Add(base, Cu(in.w0 & 0xFFFF));
        switch (op) {
        case kDsWriteB32:
        case kDsWriteB64: {
            const Id low = V(data0), high = op == kDsWriteB64 ? V(data0 + 1) : 0;
            WhenActive([&] {
                m.Store(SharedPointer(at, 0), low);
                if (high != 0) {
                    m.Store(SharedPointer(at, 1), high);
                }
            });
            return true;
        }
        case kDsWrite2B32:
        case kDsWrite2st64B32:
        case kDsWrite2B64:
        case kDsWrite2st64B64: {
            // Two values at the address plus each offset, counted in the value's size (4 or 8
            // bytes), and 64 times that for the st64 forms.
            const bool wide = op == kDsWrite2B64 || op == kDsWrite2st64B64;
            const u32 step = (wide ? 2 : 1) * (op == kDsWrite2st64B32 || op == kDsWrite2st64B64 ? 64 : 1);
            const Id first = V(data0), second = V(data1);
            const Id first_high = wide ? V(data0 + 1) : 0, second_high = wide ? V(data1 + 1) : 0;
            WhenActive([&] {
                m.Store(SharedPointer(base, offset0 * step), first);
                m.Store(SharedPointer(base, offset1 * step), second);
                if (wide) {
                    m.Store(SharedPointer(base, offset0 * step + 1), first_high);
                    m.Store(SharedPointer(base, offset1 * step + 1), second_high);
                }
            });
            return true;
        }
        case kDsReadB32: SetV(dst, m.Load(t_uint_, SharedPointer(at, 0))); return true;
        case kDsReadB64:
        case kDsRead2B32:
        case kDsRead2st64B32: {
            const bool two_places = op != kDsReadB64;
            const u32 step = op == kDsRead2st64B32 ? 64 : 1;
            const Id first = m.Load(t_uint_, two_places ? SharedPointer(base, offset0 * step) : SharedPointer(at, 0));
            const Id second = m.Load(t_uint_, two_places ? SharedPointer(base, offset1 * step) : SharedPointer(at, 1));
            SetV(dst, first);
            SetV(dst + 1, second);
            return true;
        }
        case kDsRead2B64:
        case kDsRead2st64B64: { // two 64-bit values, offsets in 8 bytes (64 times that for st64)
            const u32 step = op == kDsRead2st64B64 ? 128 : 2;
            const u32 places[4] = {offset0 * step, offset0 * step + 1, offset1 * step, offset1 * step + 1};
            Id values[4];
            for (u32 i = 0; i < 4; ++i) {
                values[i] = m.Load(t_uint_, SharedPointer(base, places[i]));
            }
            for (u32 i = 0; i < 4; ++i) {
                SetV(dst + i, values[i]);
            }
            return true;
        }
        default: break;
        }
        spv::Op atomic;
        bool returns = false;
        switch (op) {
        case kDsAddRtnU32: returns = true; [[fallthrough]];
        case kDsAddU32: atomic = spv::OpAtomicIAdd; break;
        case kDsSubU32: atomic = spv::OpAtomicISub; break;
        case kDsMinRtnI32: returns = true; [[fallthrough]];
        case kDsMinI32: atomic = spv::OpAtomicSMin; break;
        case kDsMaxRtnI32: returns = true; [[fallthrough]];
        case kDsMaxI32: atomic = spv::OpAtomicSMax; break;
        case kDsMinU32: atomic = spv::OpAtomicUMin; break;
        case kDsMaxU32: atomic = spv::OpAtomicUMax; break;
        case kDsWrxchgRtnB32: returns = true; atomic = spv::OpAtomicExchange; break;
        default: return false;
        }
        if (stage_ != Stage::Compute) {
            return false; // a lane's own memory (SharedPointer) has no atomics, and no sharer
        }
        const Id value = V(data0);
        const Id before = returns ? m.Local(t_uint_, Cu(0)) : 0;
        WhenActive([&] {
            const Id old = Atomic(atomic, SharedPointer(at, 0), value);
            if (returns) {
                m.Store(before, old);
            }
        });
        if (returns) {
            SetV(dst, m.Load(t_uint_, before));
        }
        return true;
    }

    // 64-bit floats live in two registers, the low half first.
    Id DoubleType() {
        if (t_double_ == 0) {
            m.Capability(spv::CapabilityFloat64);
            t_double_ = m.Type(spv::OpTypeFloat, {64});
        }
        return t_double_;
    }
    Id DoubleFromHalves(Id low, Id high) {
        return m.Op(spv::OpBitcast, DoubleType(),
                    {m.Op(spv::OpCompositeConstruct, m.Vector(t_uint_, 2), {low, high})});
    }
    Id DoubleOperand(u32 n, const Inst& in) {
        if (n >= 256) {
            return DoubleFromHalves(V(n - 256), V(n - 255));
        }
        if (n <= 127) {
            return DoubleFromHalves(S(n), S(n + 1));
        }
        if (n == 255) { // a literal is the upper half
            return DoubleFromHalves(Cu(0), Cu(in.literal));
        }
        float value = 0.0f;
        if (n <= 192) {
            value = static_cast<float>(n - 128);
        } else if (n <= 208) {
            value = -static_cast<float>(n - 192);
        } else if (n >= 240 && n <= 247) {
            static constexpr float kValues[8] = {0.5f, -0.5f, 1.0f, -1.0f, 2.0f, -2.0f, 4.0f, -4.0f};
            value = kValues[n - 240];
        }
        return m.Op(spv::OpFConvert, DoubleType(), {Cf(value)});
    }
    void SetDouble(u32 d, Id value) {
        const Id halves = m.Op(spv::OpBitcast, m.Vector(t_uint_, 2), {value});
        const Id low = m.Op(spv::OpCompositeExtract, t_uint_, {halves, 0});
        const Id high = m.Op(spv::OpCompositeExtract, t_uint_, {halves, 1});
        SetV(d, low);
        SetV(d + 1, high);
    }
    // One-operand instructions that take or give a 64-bit float. `source` is an operand number.
    bool EmitWideVop1(u32 op, u32 d, u32 source, const Inst& in) {
        using namespace Vop1;
        switch (op) {
        case kVCvtF64F32:
            SetDouble(d, m.Op(spv::OpFConvert, DoubleType(), {AsF(Operand(source, in))}));
            return true;
        case kVCvtF64I32:
            SetDouble(d, m.Op(spv::OpConvertSToF, DoubleType(), {AsI(Operand(source, in))}));
            return true;
        case kVCvtF64U32:
            SetDouble(d, m.Op(spv::OpConvertUToF, DoubleType(), {Operand(source, in)}));
            return true;
        case kVCvtF32F64:
            SetV(d, AsU(m.Op(spv::OpFConvert, t_float_, {DoubleOperand(source, in)})));
            return true;
        case kVCvtI32F64:
            SetV(d, AsU(m.Op(spv::OpConvertFToS, t_int_, {DoubleOperand(source, in)})));
            return true;
        case kVCvtU32F64:
            SetV(d, m.Op(spv::OpConvertFToU, t_uint_, {DoubleOperand(source, in)}));
            return true;
        case kVRcpF64: {
            const Id one = m.Op(spv::OpFConvert, DoubleType(), {Cf(1.0f)});
            SetDouble(d, m.Op(spv::OpFDiv, DoubleType(), {one, DoubleOperand(source, in)}));
            return true;
        }
        default: return false;
        }
    }

    // Sets the bits `mask` of the word at `index` to `bits` and leaves the others, in two atomic
    // steps: threads that write other parts of the same word at the same time lose nothing.
    // Called inside WhenActive.
    void MergeBits(Id index, Id bits, Id mask) {
        const Id keep = Not(mask), put = And(bits, mask);
        Atomic(spv::OpAtomicAnd, MemoryPointer(index), keep);
        Atomic(spv::OpAtomicOr, MemoryPointer(index), put);
        if (p_.resources.written_unknown) {
            Atomic(spv::OpAtomicAnd, HostPointer(index), keep);
            Atomic(spv::OpAtomicOr, HostPointer(index), put);
        } else {
            FlagWritten(index);
        }
    }

    // BUFFER_STORE_FORMAT_X..XYZW: `given` components from register `vdata` written through the
    // buffer's format (data format in bits 15..18 of the descriptor's fourth word, number format
    // in bits 12..14). The GPU converts each component to the format and writes those the format
    // has. 32-bit components are the words themselves; 8- and 16-bit ones are converted (UNORM,
    // SNORM, USCALED, SSCALED, UINT, SINT, 16-bit FLOAT) and merged into their words. The packed
    // formats (10-11-11, 11-11-10, 10-10-10-2, 2-10-10-10) are not written: the renderer warns.
    // An element sits at a multiple of its size, as the formats ask.
    bool EmitFormattedStore(u32 given, u32 vdata, Id offset, Id format_word) {
        stores_formatted_ = true;
        const Id index = Shr(offset, Cu(2));
        const Id data_format = And(Shr(format_word, Cu(15)), Cu(0xF));
        const Id number_format = And(Shr(format_word, Cu(12)), Cu(7));
        // The table of LoadElement: per data format, four bits each, how many components and
        // their width (1 = 8 bits, 2 = 16, 3 = 32, 4 = packed).
        const Id nibble = Shl(And(data_format, Cu(7)), Cu(2));
        const Id low_half = Cmp(spv::OpULessThan, data_format, Cu(8));
        const Id components = And(Shr(Sel(low_half, Cu(0x00212110), Cu(0x04342444)), nibble), Cu(0xF));
        const Id width = And(Shr(Sel(low_half, Cu(0x00231210), Cu(0x03323144)), nibble), Cu(0xF));
        const Id is8 = Cmp(spv::OpIEqual, width, Cu(1));
        const Id is16 = Cmp(spv::OpIEqual, width, Cu(2));
        const Id is32 = Cmp(spv::OpIEqual, width, Cu(3));
        const Id written = m.Ext(GLSLstd450UMin, t_uint_, {components, Cu(given)});
        const auto format_is = [&](u32 n) { return Cmp(spv::OpIEqual, number_format, Cu(n)); };
        const Id maximum = Sel(is8, Cu(0xFF), Cu(0xFFFF));
        const Id maximum_f = m.Op(spv::OpConvertUToF, t_float_, {maximum});
        const Id half_f = m.Op(spv::OpConvertUToF, t_float_, {Shr(maximum, Cu(1))});
        const Id lowest_f = FBin(spv::OpFSub, m.Op(spv::OpFNegate, t_float_, {half_f}), Cf(1.0f));
        const Id t_vec2 = m.Vector(t_float_, 2);
        // NMax/NMin: a NaN becomes the low end.
        const auto clamp = [&](Id x, Id low, Id high) {
            return m.Ext(GLSLstd450NMin, t_float_, {m.Ext(GLSLstd450NMax, t_float_, {x, low}), high});
        };
        const auto nearest = [&](Id x) { return m.Ext(GLSLstd450RoundEven, t_float_, {x}); };

        Id values[4];
        Id low_bits = Cu(0), low_mask = Cu(0), high_bits = Cu(0), high_mask = Cu(0);
        for (u32 i = 0; i < given; ++i) {
            values[i] = V(vdata + i);
            const Id f = AsF(values[i]);
            const Id unorm = m.Op(spv::OpConvertFToU, t_uint_,
                                  {nearest(FBin(spv::OpFMul, clamp(f, Cf(0.0f), Cf(1.0f)), maximum_f))});
            const Id snorm = AsU(m.Op(spv::OpConvertFToS, t_int_,
                                      {nearest(FBin(spv::OpFMul, clamp(f, Cf(-1.0f), Cf(1.0f)), half_f))}));
            // Format 6 (no zero): the inverse of (2x + 1) / maximum.
            const Id snorm_no_zero = AsU(m.Op(
                spv::OpConvertFToS, t_int_,
                {nearest(FBin(spv::OpFMul,
                              FBin(spv::OpFSub, FBin(spv::OpFMul, clamp(f, Cf(-1.0f), Cf(1.0f)), maximum_f), Cf(1.0f)),
                              Cf(0.5f)))}));
            const Id uscaled = m.Op(spv::OpConvertFToU, t_uint_, {clamp(f, Cf(0.0f), maximum_f)});
            const Id sscaled = AsU(m.Op(spv::OpConvertFToS, t_int_, {clamp(f, lowest_f, half_f)}));
            const Id half_float = m.Ext(GLSLstd450PackHalf2x16, t_uint_,
                                        {m.Op(spv::OpCompositeConstruct, t_vec2, {f, Cf(0.0f)})});
            const Id converted =
                Sel(format_is(0), unorm,
                Sel(format_is(1), snorm, Sel(format_is(6), snorm_no_zero,
                Sel(format_is(2), uscaled,
                Sel(format_is(3), sscaled,
                Sel(BoolAnd(format_is(7), is16), half_float, values[i]))))));
            // 8-bit components all go to the first word; 16-bit ones two to a word.
            const Id shift = Sel(is8, Cu(8 * i), Cu(16 * (i & 1)));
            const Id mask = Sel(Cmp(spv::OpULessThan, Cu(i), written), Shl(maximum, shift), Cu(0));
            const Id bits = And(Shl(And(converted, maximum), shift), mask);
            if (i < 2) {
                low_bits = Or(low_bits, bits);
                low_mask = Or(low_mask, mask);
            } else {
                low_bits = Or(low_bits, Sel(is8, bits, Cu(0)));
                low_mask = Or(low_mask, Sel(is8, mask, Cu(0)));
                high_bits = Or(high_bits, Sel(is16, bits, Cu(0)));
                high_mask = Or(high_mask, Sel(is16, mask, Cu(0)));
            }
        }
        const Id place = Shl(And(offset, Cu(3)), Cu(3)); // a 1- or 2-byte element inside its word
        low_bits = Shl(low_bits, place);
        low_mask = Shl(low_mask, place);
        high_bits = Shl(high_bits, place);
        high_mask = Shl(high_mask, place);

        const Id range = also_needed_;
        const auto guarded = [&](Id condition, auto body) {
            also_needed_ = range != 0 ? BoolAnd(range, condition) : condition;
            WhenActive(body);
        };
        for (u32 i = 0; i < given; ++i) {
            guarded(BoolAnd(is32, Cmp(spv::OpULessThan, Cu(i), written)), [&] {
                m.Store(MemoryPointer(Add(index, Cu(i))), values[i]);
                if (p_.resources.written_unknown) {
                    m.Store(HostPointer(Add(index, Cu(i))), values[i]);
                } else {
                    FlagWritten(Add(index, Cu(i)));
                }
            });
        }
        guarded(BoolAnd(BoolOr(is8, is16), NotZero(low_mask)), [&] { MergeBits(index, low_bits, low_mask); });
        guarded(BoolAnd(is16, NotZero(high_mask)),
                [&] { MergeBits(Add(index, Cu(1)), high_bits, high_mask); });
        also_needed_ = range;
        LockstepBarrier();
        return true;
    }

    // A write to memory through a buffer descriptor, or an atomic operation on it. Writes are
    // whole aligned words; a byte or a 16-bit write changes its part of the word. `format_word`
    // is the descriptor's fourth word, for the writes through the buffer's format.
    bool EmitBufferStore(const Inst& in, u32 op, Id offset, Id format_word) {
        using namespace Mubuf;
        // Vertex programs: whole words (buffer_store_dword to dwordx4), when the card lets vertex
        // programs write (SetVertexStores). The game's 63DC0A0C (the mission Heaven's Hellfire)
        // keeps a number per vertex in a buffer it reads, changes and writes back each time it
        // draws (buffer_store_dword v8, v0 idxen, under v_cmpx_gt_u32 s18 > v0: the vertex's
        // number below the buffer's record count). A translation for the translator check
        // (capture_) leaves the store out: the check draws the program once more, and that draw
        // must not change the game's memory (in 63DC0A0C only the exports follow the store; a
        // program that read back what it stored would show as a difference in the check).
        const bool whole_words = op >= kBufferStoreDword && op <= kBufferStoreDwordx3;
        if (stage_ == Stage::Vertex && whole_words && g_vertex_stores && capture_) {
            return true;
        }
        if (stage_ != Stage::Compute && !(stage_ == Stage::Pixel && setup_->pixel_stores && whole_words) &&
            !(stage_ == Stage::Vertex && g_vertex_stores && whole_words)) {
            return false;
        }
        const u32 vdata = (in.w1 >> 8) & 0xFF;
        const Id index = Shr(offset, Cu(2));
        if (op >= kBufferStoreFormatX && op <= kBufferStoreFormatXyzw) {
            return EmitFormattedStore(op - kBufferStoreFormatX + 1, vdata, offset, format_word);
        }
        u32 words = 0;
        switch (op) {
        case kBufferStoreDword: words = 1; break;
        case kBufferStoreDwordx2: words = 2; break;
        case kBufferStoreDwordx3: words = 3; break;
        case kBufferStoreDwordx4: words = 4; break;
        default: break;
        }
        if (words != 0) {
            Id values[4];
            for (u32 i = 0; i < words; ++i) {
                values[i] = V(vdata + i);
            }
            WhenActive([&] {
                for (u32 i = 0; i < words; ++i) {
                    m.Store(MemoryPointer(Add(index, Cu(i))), values[i]);
                    if (p_.resources.written_unknown) {
                        m.Store(HostPointer(Add(index, Cu(i))), values[i]);
                    }
                }
                if (!p_.resources.written_unknown) {
                    FlagWritten(index);
                    if (words > 1) {
                        FlagWritten(Add(index, Cu(words - 1))); // the words may straddle two pieces
                    }
                }
            }, true);
            LockstepBarrier();
            return true;
        }
        if (op == kBufferStoreByte || op == kBufferStoreShort) {
            const Id shift = Shl(And(offset, Cu(3)), Cu(3));
            const Id field = Shl(Cu(op == kBufferStoreByte ? 0xFF : 0xFFFF), shift);
            const Id bits = Shl(V(vdata), shift);
            WhenActive([&] { MergeBits(index, bits, field); });
            LockstepBarrier();
            return true;
        }
        spv::Op atomic;
        switch (op) {
        case kBufferAtomicSwap: atomic = spv::OpAtomicExchange; break;
        case kBufferAtomicAdd: atomic = spv::OpAtomicIAdd; break;
        case kBufferAtomicSub: atomic = spv::OpAtomicISub; break;
        case kBufferAtomicSmin: atomic = spv::OpAtomicSMin; break;
        case kBufferAtomicUmin: atomic = spv::OpAtomicUMin; break;
        case kBufferAtomicSmax: atomic = spv::OpAtomicSMax; break;
        case kBufferAtomicUmax: atomic = spv::OpAtomicUMax; break;
        case kBufferAtomicAnd: atomic = spv::OpAtomicAnd; break;
        case kBufferAtomicOr: atomic = spv::OpAtomicOr; break;
        case kBufferAtomicXor: atomic = spv::OpAtomicXor; break;
        default: return false;
        }
        const Id value = V(vdata);
        const Id before = m.Local(t_uint_, Cu(0));
        WhenActive([&] {
            m.Store(before, Atomic(atomic, MemoryPointer(index), value));
            if (p_.resources.written_unknown) {
                Atomic(atomic, HostPointer(index), value); // the same step on the game's own pages
            } else {
                FlagWritten(index);
            }
        });
        if (((in.w0 >> 14) & 1) != 0) { // the instruction asks for the value that was there
            SetV(vdata, m.Load(t_uint_, before));
        }
        LockstepBarrier();
        return true;
    }

    // A VOP1, VOP2 or VOPC instruction with an SDWA word (Decode). The word, in bits:
    //   [7:0] the first source's register; [23] S0: it is a scalar register or constant code
    //         (else a vector register); [31] S1: the same for the second source, whose number is
    //         the instruction's own vsrc1 field (bits 9..16)
    //   [18:16] / [26:24] SRC0_SEL / SRC1_SEL: which part of the source is used: 0..3 byte 0..3,
    //         4 the low half, 5 the high half, 6 all 32 bits; [19] / [27] SEXT: the part is
    //         sign-extended (else zero-extended); [20] / [28] NEG and [21] / [29] ABS: -x and |x|
    //         of the float, as VOP3's source modifiers (|x| first)
    //   VOP1, VOP2: [10:8] DST_SEL, the part of the destination written (numbered as the sources),
    //         from the low bits of the result; [12:11] DST_UNUSED, the rest of it: 0 zero, 1 zero
    //         below the part and its sign above it, 2 kept; [13] CLAMP and [15:14] OMOD as VOP3's
    //         (float results only: scaled by 2, 4 or 0.5, then clamped to [0, 1])
    //   VOPC: [15] SD: the result goes to the scalar pair [14:8] names instead of VCC
    // The game's programs that use it (all PS4 Pro programs) select whole words, take |x| and -x,
    // a constant or scalar as the second source (v_cndmask_b32 v22, 0, 1), the high half of a
    // register (v_mov_b32 v11, v42 [word1]) and doubled results (OMOD 1).
    bool EmitSdwa(const Inst& in) {
        const u32 w = in.w0, word = in.w1;
        const auto source = [&](u32 code, bool scalar, u32 shift) -> Id {
            const u32 sel = (word >> shift) & 7;
            const bool sext = ((word >> (shift + 3)) & 1) != 0, negate = ((word >> (shift + 4)) & 1) != 0,
                       absolute = ((word >> (shift + 5)) & 1) != 0;
            if (sel == 7 || (scalar && (code == 249 || code == 250 || code >= 254))) {
                return 0;
            }
            Id value = scalar ? Operand(code, in) : V(code);
            if (sel != 6) {
                const u32 offset = sel < 4 ? 8 * sel : 16 * (sel - 4), bits = sel < 4 ? 8 : 16;
                value = m.Op(sext ? spv::OpBitFieldSExtract : spv::OpBitFieldUExtract, t_uint_,
                             {value, Cu(offset), Cu(bits)});
            }
            if (absolute || negate) {
                Id f = AsF(value);
                if (absolute) {
                    f = FloatExt(GLSLstd450FAbs, f);
                }
                if (negate) {
                    f = m.Op(spv::OpFNegate, t_float_, {f});
                }
                value = AsU(f);
            }
            return value;
        };
        const Id a = source(word & 0xFF, ((word >> 23) & 1) != 0, 16);
        const Id b = in.format == Format::Vop1 ? Cu(0) : source((w >> 9) & 0xFF, ((word >> 31) & 1) != 0, 24);
        if (a == 0 || b == 0) {
            return false;
        }
        if (in.format == Format::Vopc) {
            return EmitCompare((w >> 17) & 0xFF, a, b, ((word >> 15) & 1) != 0 ? (word >> 8) & 0x7F : kVcc);
        }
        const u32 d = (w >> 17) & 0xFF;
        const u32 dst_sel = (word >> 8) & 7, unused = (word >> 11) & 3, omod = (word >> 14) & 3;
        const bool clamp = ((word >> 13) & 1) != 0;
        if (dst_sel == 7 || unused == 3) {
            return false;
        }
        const Id old = V(d);
        bool float_result = false;
        if (in.format == Format::Vop1) {
            using namespace Vop1;
            const u32 op = (w >> 9) & 0xFF;
            if (op == kVReadfirstlaneB32 || op == kVNop) {
                return false;
            }
            // The ones whose result is a float (FloatVop1's, and the conversions to float).
            float_result = op == kVCvtF32I32 || op == kVCvtF32U32 || op == kVFractF32 || op == kVTruncF32 ||
                           op == kVCeilF32 || op == kVRndneF32 || op == kVFloorF32 || op == kVExpF32 ||
                           op == kVLogF32 || op == kVLogClampF32 || op == kVRcpF32 || op == kVRcpClampF32 ||
                           op == kVRcpLegacyF32 || op == kVRcpIflagF32 || op == kVRsqF32 || op == kVRsqClampF32 ||
                           op == kVRsqLegacyF32 || op == kVSqrtF32 || op == kVSinF32 || op == kVCosF32;
            const u32 code = word & 0xFF;
            conversion_source_ = ((word >> 23) & 1) == 0 && ((word >> 16) & 7) == 6 ? code : ~0u;
            const bool known = EmitVop1(op, d, a);
            conversion_source_ = ~0u;
            if (!known) {
                return false;
            }
        } else {
            using namespace Vop2;
            const u32 op = (w >> 25) & 0x3F;
            // Not with SDWA: the lane moves, the forms with a constant word, and v_mac_f32 (its
            // third value is the whole destination).
            if (op == kVReadlaneB32 || op == kVWritelaneB32 || op == kVMadmkF32 || op == kVMadakF32 ||
                op == kVMacF32) {
                return false;
            }
            float_result = op == kVAddF32 || op == kVSubF32 || op == kVSubrevF32 || op == kVMulF32 ||
                           op == kVMulLegacyF32 || op == kVMinF32 || op == kVMaxF32 || op == kVMinLegacyF32 ||
                           op == kVMaxLegacyF32;
            if (!EmitVop2(op, d, a, b, in)) {
                return false;
            }
        }
        if ((omod != 0 || clamp) && !float_result) {
            return false; // an integer result's saturation: not used by the game's programs
        }
        if (omod == 0 && !clamp && dst_sel == 6) {
            return true;
        }
        Id result = V(d);
        if (omod != 0 || clamp) {
            Id f = AsF(result);
            if (omod != 0) {
                f = FBin(spv::OpFMul, f, Cf(omod == 1 ? 2.0f : omod == 2 ? 4.0f : 0.5f));
            }
            if (clamp) {
                f = m.Ext(GLSLstd450NClamp, t_float_, {f, Cf(0.0f), Cf(1.0f)});
            }
            result = AsU(f);
        }
        if (dst_sel != 6) {
            const u32 offset = dst_sel < 4 ? 8 * dst_sel : 16 * (dst_sel - 4), bits = dst_sel < 4 ? 8 : 16;
            const Id field = m.Op(spv::OpBitFieldInsert, t_uint_, {Cu(0), result, Cu(offset), Cu(bits)});
            if (unused == 2) {
                result = m.Op(spv::OpBitFieldInsert, t_uint_, {old, result, Cu(offset), Cu(bits)});
            } else if (unused == 1 && offset + bits < 32) {
                // The field's top bit copied into every bit above it.
                const Id sign = m.Op(spv::OpBitFieldSExtract, t_uint_, {result, Cu(bits - 1), Cu(1)});
                result = Or(field, Shl(sign, Cu(offset + bits)));
            } else {
                result = field;
            }
        }
        SetV(d, result);
        return true;
    }

    void EmitInst(const Inst& in) {
        const u32 w = in.w0;
        bool known = true;
        if (in.sdwa && !EmitSdwa(in)) {
            Fail("instruction with an SDWA word (operand 249) not translated", in);
        }
        switch (in.sdwa ? Format::Unknown : in.format) {
        case Format::Sopp: // only the barrier of compute programs gets here
            m.Do(spv::OpControlBarrier, {Cu(2), Cu(2), Cu(0x108)});
            break;
        case Format::Ds: known = EmitShared(in); break;
        case Format::Sopc: known = EmitSopc(in); break;
        case Format::Sop1: known = EmitSop1(in); break;
        case Format::Sopk: known = EmitSopk(in); break;
        case Format::Sop2: known = EmitSop2(in); break;
        case Format::Smrd: known = EmitSmrd(in); break;
        case Format::Vop3: known = EmitVop3(in); break;
        case Format::Mubuf:
        case Format::Mtbuf: known = EmitBufferLoad(in); break;
        case Format::Exp: known = EmitExport(in); break;
        case Format::Mimg: known = EmitImage(in); break;
        case Format::Vintrp: known = EmitInterp(in); break;
        case Format::Vop1:
            if (((w >> 9) & 0xFF) == Vop1::kVReadfirstlaneB32) {
                // The value of the wave's first lane, into a scalar register. One lane is
                // modelled: its own value, which is the same when the wave agrees on it.
                SetS((w >> 17) & 0x7F, Operand(w & 0x1FF, in));
            } else if (!EmitWideVop1((w >> 9) & 0xFF, (w >> 17) & 0xFF, w & 0x1FF, in)) {
                conversion_source_ = (w & 0x1FF) >= 256 ? (w & 0x1FF) - 256 : ~0u;
                known = EmitVop1((w >> 9) & 0xFF, (w >> 17) & 0xFF, Operand(w & 0x1FF, in));
                conversion_source_ = ~0u;
            }
            break;
        case Format::Vopc:
            known = EmitCompare((w >> 17) & 0xFF, Operand(w & 0x1FF, in), V((w >> 9) & 0xFF), kVcc);
            break;
        case Format::Vop2:
            if (((w >> 25) & 0x3F) == Vop2::kVReadlaneB32 || ((w >> 25) & 0x3F) == Vop2::kVWritelaneB32) {
                known = EmitLane(((w >> 25) & 0x3F) == Vop2::kVWritelaneB32, (w >> 17) & 0xFF, w & 0x1FF,
                                 (w >> 9) & 0xFF, in);
                break;
            }
            known = EmitVop2((w >> 25) & 0x3F, (w >> 17) & 0xFF, Operand(w & 0x1FF, in),
                             V((w >> 9) & 0xFF), in);
            break;
        default: known = in.sdwa; break; // EmitSdwa above
        }
        if (!known) {
            Fail("instruction not translated", in);
        }
        // gpu_debug_cs, and gpu_debug_ps with gpu_debug_at: three registers as this instruction left
        // them, for the program's stores (compute) or in place of its colour (pixel).
        const u32 debug_at = compute_ != nullptr ? compute_->debug_at : setup_ != nullptr ? setup_->debug_at : 0;
        if (debug_at != 0 && in.address == p_.start + debug_at - 1) {
            const u32 first = compute_ != nullptr ? compute_->debug_register : setup_->debug_register;
            for (u32 i = 0; i < 3; ++i) {
                m.Store(DebugValue(i), V((first - 1 + i) & 0xFF));
            }
        }
    }

    // gpu_debug_cs: the registers caught after the chosen instruction (zero where it did not run).
    Id DebugValue(u32 i) {
        if (debug_values_[i] == 0) {
            debug_values_[i] = m.Local(t_uint_, Cu(0));
        }
        return debug_values_[i];
    }

    // The caller stores the block's values (StoreBlockValues) when control goes on to another
    // block; after the last block of a run nothing reads the registers any more.
    void EmitBlock(const Block& block) {
        BeginBlockValues();
        for (const Inst& in : block.insts) {
            EmitInst(in);
        }
    }

    Id BranchCondition(u32 op) {
        switch (op) {
        case Sopp::kSCbranchScc0: return BoolNot(Scc());
        case Sopp::kSCbranchScc1: return Scc();
        case Sopp::kSCbranchVccz: return PairIsZero(kVcc);
        case Sopp::kSCbranchVccnz: return BoolNot(PairIsZero(kVcc));
        case Sopp::kSCbranchExecz: return PairIsZero(kExec);
        default: return BoolNot(PairIsZero(kExec));
        }
    }

    // ---- structured flow ------------------------------------------------------------------------
    // Every loop of the game's programs is a natural loop: one header that dominates it, one back
    // edge. Each loop becomes one SPIR-V loop (OpLoopMerge, a one-block continue construct) that
    // runs its body once per turn; inside a body, and at the top, the blocks and inner loops come
    // in an order where each follows the ones that lead to it, each inside `if (reached)`, as
    // EmitGuarded does. An edge stores "reached" for its target, or "again" for the loop when it
    // goes back to the header; an edge out of a loop just marks its target, and the loop ends
    // when "again" is not set. Every thread thus runs the same sequence of blocks as with
    // EmitDispatch, but the driver sees where values are alive and where the threads meet again.
    struct LoopShape {
        size_t header = 0, latch = 0;
        s32 parent = -1;
        std::vector<bool> inside;  // per block
        std::vector<size_t> order; // nodes of the body but the header; n >= block count: loop n - count
    };
    struct FlowShape {
        std::vector<std::vector<size_t>> successors;
        std::vector<LoopShape> loops;
        std::vector<s32> innermost; // per block: its innermost loop, -1 at the top
        std::vector<s32> header_of; // per block: the loop it is the header of, -1
        std::vector<size_t> top;    // nodes of the top level
        std::vector<bool> reachable;
    };

    bool ShapeFlow(FlowShape* shape, std::string* why) {
        const size_t count = p_.blocks.size();
        std::map<u64, size_t> index_of;
        for (size_t i = 0; i < count; ++i) {
            index_of[p_.blocks[i].address] = i;
        }
        shape->successors.assign(count, {});
        for (size_t i = 0; i < count; ++i) {
            const Block& block = p_.blocks[i];
            const u64 targets[2] = {block.target, block.otherwise};
            const u32 used = block.end == Block::End::Stop ? 0 : block.end == Block::End::Jump ? 1 : 2;
            for (u32 k = 0; k < used; ++k) {
                const auto found = index_of.find(targets[k]);
                if (found == index_of.end()) {
                    *why = "a branch leaves the program";
                    return false;
                }
                shape->successors[i].push_back(found->second);
            }
        }
        // Depth-first from the entry: postorder numbers, and the edges that go back to a block
        // still on the way (retreating edges).
        std::vector<u32> post(count, ~0u), state(count, 0); // state: 0 new, 1 on the way, 2 done
        std::vector<std::pair<size_t, size_t>> retreating;
        std::vector<size_t> postorder;
        {
            std::vector<std::pair<size_t, size_t>> stack = {{p_.entry, 0}};
            state[p_.entry] = 1;
            while (!stack.empty()) {
                const size_t b = stack.back().first;
                const size_t next = stack.back().second;
                if (next < shape->successors[b].size()) {
                    stack.back().second += 1;
                    const size_t t = shape->successors[b][next];
                    if (state[t] == 0) {
                        state[t] = 1;
                        stack.push_back({t, 0});
                    } else if (state[t] == 1) {
                        retreating.push_back({b, t});
                    }
                } else {
                    state[b] = 2;
                    post[b] = static_cast<u32>(postorder.size());
                    postorder.push_back(b);
                    stack.pop_back();
                }
            }
        }
        shape->reachable.assign(count, false);
        for (const size_t b : postorder) {
            shape->reachable[b] = true;
        }
        // Dominators (Cooper, Harvey and Kennedy's iteration in reverse postorder).
        std::vector<std::vector<size_t>> predecessors(count);
        for (size_t i = 0; i < count; ++i) {
            if (shape->reachable[i]) {
                for (const size_t t : shape->successors[i]) {
                    predecessors[t].push_back(i);
                }
            }
        }
        std::vector<size_t> idom(count, count);
        idom[p_.entry] = p_.entry;
        const auto intersect = [&](size_t a, size_t b) {
            while (a != b) {
                while (post[a] < post[b]) {
                    a = idom[a];
                }
                while (post[b] < post[a]) {
                    b = idom[b];
                }
            }
            return a;
        };
        for (bool changed = true; changed;) {
            changed = false;
            for (size_t k = postorder.size(); k-- > 0;) {
                const size_t b = postorder[k];
                if (b == p_.entry) {
                    continue;
                }
                size_t dom = count;
                for (const size_t p : predecessors[b]) {
                    if (idom[p] != count) {
                        dom = dom == count ? p : intersect(p, dom);
                    }
                }
                if (dom != idom[b]) {
                    idom[b] = dom;
                    changed = true;
                }
            }
        }
        const auto dominates = [&](size_t a, size_t b) {
            for (;;) {
                if (a == b) {
                    return true;
                }
                if (b == p_.entry) {
                    return false;
                }
                b = idom[b];
            }
        };
        // Loops: every retreating edge has to go to a block that dominates where it comes from
        // (a back edge), one per header, and no loop may start at the entry.
        shape->header_of.assign(count, -1);
        for (const auto& [latch, header] : retreating) {
            if (!dominates(header, latch)) {
                *why = "a loop with two ways in";
                return false;
            }
            if (header == p_.entry) {
                *why = "a loop at the program's start";
                return false;
            }
            if (shape->header_of[header] >= 0) {
                *why = "a loop with two ways back";
                return false;
            }
            LoopShape loop;
            loop.header = header;
            loop.latch = latch;
            loop.inside.assign(count, false);
            loop.inside[header] = true;
            std::vector<size_t> work = {latch};
            while (!work.empty()) {
                const size_t b = work.back();
                work.pop_back();
                if (loop.inside[b]) {
                    continue;
                }
                loop.inside[b] = true;
                for (const size_t p : predecessors[b]) {
                    work.push_back(p);
                }
            }
            shape->header_of[header] = static_cast<s32>(shape->loops.size());
            shape->loops.push_back(std::move(loop));
        }
        const size_t loops = shape->loops.size();
        std::vector<size_t> sizes(loops, 0);
        for (size_t l = 0; l < loops; ++l) {
            for (const bool in : shape->loops[l].inside) {
                sizes[l] += in ? 1 : 0;
            }
        }
        // Each block's innermost loop, and each loop's parent: the smallest other loop that holds
        // its header (natural loops are nested or apart).
        shape->innermost.assign(count, -1);
        for (size_t b = 0; b < count; ++b) {
            for (size_t l = 0; l < loops; ++l) {
                const s32 now = shape->innermost[b];
                if (shape->loops[l].inside[b] && (now < 0 || sizes[l] < sizes[static_cast<size_t>(now)])) {
                    shape->innermost[b] = static_cast<s32>(l);
                }
            }
        }
        for (size_t l = 0; l < loops; ++l) {
            LoopShape& loop = shape->loops[l];
            for (size_t o = 0; o < loops; ++o) {
                if (o != l && shape->loops[o].inside[loop.header] && sizes[o] > sizes[l] &&
                    (loop.parent < 0 || sizes[o] < sizes[static_cast<size_t>(loop.parent)])) {
                    loop.parent = static_cast<s32>(o);
                }
            }
        }
        // The node a block stands for at the level `region` (-1: the top): the block itself, or
        // the loop of that level that holds it; `outside` when the level does not hold it.
        const size_t outside = count + loops;
        const auto node_of = [&](size_t b, s32 region) -> size_t {
            s32 l = shape->innermost[b];
            if (l == region) {
                return b;
            }
            while (l >= 0 && shape->loops[static_cast<size_t>(l)].parent != region) {
                l = shape->loops[static_cast<size_t>(l)].parent;
            }
            return l < 0 ? outside : count + static_cast<size_t>(l);
        };
        const auto block_order = [&](size_t node) {
            return node < count ? node : shape->loops[node - count].header;
        };
        // The nodes of one level, in an order where each comes after those that lead to it (the
        // program order when there is a choice).
        const auto arrange = [&](s32 region, std::vector<size_t>* out) {
            const size_t own_header = region >= 0 ? shape->loops[static_cast<size_t>(region)].header : count;
            std::vector<size_t> nodes;
            for (size_t b = 0; b < count; ++b) {
                const size_t node = shape->reachable[b] && b != own_header ? node_of(b, region) : outside;
                if (node != outside && std::find(nodes.begin(), nodes.end(), node) == nodes.end()) {
                    nodes.push_back(node);
                }
            }
            std::map<size_t, u32> arrivals;
            std::map<size_t, std::vector<size_t>> after;
            for (const size_t node : nodes) {
                arrivals[node] = 0;
            }
            for (size_t b = 0; b < count; ++b) {
                if (!shape->reachable[b] || b == own_header) {
                    continue;
                }
                const size_t from = node_of(b, region);
                if (arrivals.find(from) == arrivals.end()) {
                    continue;
                }
                for (const size_t t : shape->successors[b]) {
                    const size_t to = t == own_header ? outside : node_of(t, region);
                    if (to == from || arrivals.find(to) == arrivals.end()) {
                        continue; // inside one inner loop, back to this level's header, or out of it
                    }
                    after[from].push_back(to);
                    ++arrivals[to];
                }
            }
            std::vector<bool> placed(outside + 1, false);
            while (out->size() < nodes.size()) {
                size_t pick = outside;
                for (const size_t node : nodes) {
                    if (!placed[node] && arrivals[node] == 0 &&
                        (pick == outside || block_order(node) < block_order(pick))) {
                        pick = node;
                    }
                }
                if (pick == outside) {
                    return false;
                }
                placed[pick] = true;
                out->push_back(pick);
                for (const size_t next : after[pick]) {
                    --arrivals[next];
                }
            }
            return true;
        };
        if (!arrange(-1, &shape->top)) {
            *why = "no order for the top level";
            return false;
        }
        for (size_t l = 0; l < loops; ++l) {
            if (!arrange(static_cast<s32>(l), &shape->loops[l].order)) {
                *why = "no order for a loop's body";
                return false;
            }
        }
        if (shape->top.empty() || shape->top[0] != p_.entry) {
            *why = "the entry does not come first";
            return false;
        }
        return true;
    }

    // Where a block goes on: "reached" for its target, or "again" when the edge is its loop's
    // way back to the header.
    void EmitEdges(const FlowShape& shape, size_t b, const std::vector<Id>& reached, const std::vector<Id>& again) {
        const Block& block = p_.blocks[b];
        if (block.end == Block::End::Stop) {
            return;
        }
        Id conditions[2] = {m.ConstBool(true), 0};
        if (block.end == Block::End::Branch) {
            conditions[0] = BranchCondition(block.condition);
            conditions[1] = BoolNot(conditions[0]);
        }
        StoreBlockValues();
        for (size_t k = 0; k < shape.successors[b].size(); ++k) {
            const size_t t = shape.successors[b][k];
            const s32 loop = shape.header_of[t];
            const bool back = loop >= 0 && shape.loops[static_cast<size_t>(loop)].inside[b];
            const Id flag = back ? again[static_cast<size_t>(loop)] : reached[t];
            if (block.end == Block::End::Jump) {
                m.Store(flag, m.ConstBool(true));
            } else {
                m.Store(flag, BoolOr(m.Load(t_bool_, flag), conditions[k]));
            }
        }
    }

    void EmitNodes(const FlowShape& shape, const std::vector<size_t>& nodes, const std::vector<Id>& reached,
                   const std::vector<Id>& again, Id turns) {
        const size_t count = p_.blocks.size();
        for (const size_t node : nodes) {
            const size_t first = node < count ? node : shape.loops[node - count].header;
            const bool guarded = first != p_.entry;
            const Id after = m.NewId();
            if (guarded) {
                const Id body = m.NewId();
                const Id condition = m.Load(t_bool_, reached[first]);
                m.Do(spv::OpSelectionMerge, {after, 0});
                m.Do(spv::OpBranchConditional, {condition, body, after});
                m.Label(body);
            }
            if (node < count) {
                EmitBlock(p_.blocks[node]);
                EmitEdges(shape, node, reached, again);
            } else {
                EmitLoop(shape, node - count, reached, again, turns);
            }
            if (guarded) {
                m.Do(spv::OpBranch, {after});
                m.Label(after);
            }
        }
    }

    void EmitLoop(const FlowShape& shape, size_t l, const std::vector<Id>& reached, const std::vector<Id>& again,
                  Id turns) {
        const LoopShape& loop = shape.loops[l];
        const Id head = m.NewId(), body = m.NewId(), next = m.NewId(), merge = m.NewId();
        m.Do(spv::OpBranch, {head});
        m.Label(head);
        m.Do(spv::OpLoopMerge, {merge, next, 0});
        m.Do(spv::OpBranch, {body});
        m.Label(body);
        // A turn starts with nothing of the body reached but the header.
        m.Store(again[l], m.ConstBool(false));
        for (size_t b = 0; b < loop.inside.size(); ++b) {
            if (loop.inside[b] && b != loop.header && reached[b] != 0) {
                m.Store(reached[b], m.ConstBool(false));
            }
        }
        EmitBlock(p_.blocks[loop.header]);
        EmitEdges(shape, loop.header, reached, again);
        EmitNodes(shape, loop.order, reached, again, turns);
        m.Do(spv::OpBranch, {next});
        m.Label(next);
        // A loop whose count comes from wrong data must not hang the card: the loops of a program
        // give up after kMostLoopTurns turns in all.
        const Id turn = Add(m.Load(t_uint_, turns), Cu(1));
        m.Store(turns, turn);
        const Id go_on = BoolAnd(m.Load(t_bool_, again[l]), Cmp(spv::OpULessThanEqual, turn, Cu(kMostLoopTurns)));
        m.Do(spv::OpBranchConditional, {go_on, head, merge});
        m.Label(merge);
    }

    // False, with nothing written, when the program's flow does not have that shape (EmitDispatch
    // then; `flow_note_` says why).
    bool EmitStructured() {
        FlowShape shape;
        if (!ShapeFlow(&shape, &flow_note_)) {
            return false;
        }
        const size_t count = p_.blocks.size();
        std::vector<Id> reached(count, 0), again(shape.loops.size(), 0);
        for (size_t i = 0; i < count; ++i) {
            if (i != p_.entry && shape.reachable[i]) {
                reached[i] = m.Local(t_bool_, m.ConstBool(false));
            }
        }
        for (Id& flag : again) {
            flag = m.Local(t_bool_, m.ConstBool(false));
        }
        const Id turns = m.Local(t_uint_, Cu(0));
        EmitNodes(shape, shape.top, reached, again, turns);
        return true;
    }


    // The blocks in an order where each comes after every block that leads to it, each one inside
    // `if (reached)`. False, with nothing written, when the program has a loop.
    bool EmitGuarded() {
        const size_t count = p_.blocks.size();
        std::map<u64, size_t> index_of;
        for (size_t i = 0; i < count; ++i) {
            index_of[p_.blocks[i].address] = i;
        }
        std::vector<std::vector<size_t>> successors(count);
        std::vector<u32> arrivals(count, 0);
        for (size_t i = 0; i < count; ++i) {
            const Block& block = p_.blocks[i];
            const u64 targets[2] = {block.target, block.otherwise};
            const u32 used = block.end == Block::End::Stop ? 0 : block.end == Block::End::Jump ? 1 : 2;
            for (u32 k = 0; k < used; ++k) {
                const auto found = index_of.find(targets[k]);
                if (found == index_of.end()) {
                    return false; // a branch out of the program: the general form reports it
                }
                successors[i].push_back(found->second);
                ++arrivals[found->second];
            }
        }
        if (arrivals[p_.entry] != 0) {
            return false;
        }
        // The blocks are in address order: taking the first ready one keeps the program's order.
        std::vector<size_t> order;
        std::vector<bool> placed(count, false);
        while (order.size() < count) {
            size_t pick = count;
            for (size_t i = 0; i < count && pick == count; ++i) {
                if (!placed[i] && arrivals[i] == 0 && (i == p_.entry || !order.empty())) {
                    pick = i;
                }
            }
            if (pick == count) {
                return false; // what is left forms a loop
            }
            placed[pick] = true;
            order.push_back(pick);
            for (const size_t next : successors[pick]) {
                --arrivals[next];
            }
        }

        std::vector<Id> reached(count);
        for (size_t i = 0; i < count; ++i) {
            reached[i] = i == p_.entry ? 0 : m.Local(t_bool_, m.ConstBool(false));
        }
        for (const size_t i : order) {
            const Block& block = p_.blocks[i];
            const Id after = m.NewId();
            if (i != p_.entry) {
                const Id body = m.NewId();
                const Id condition = m.Load(t_bool_, reached[i]);
                m.Do(spv::OpSelectionMerge, {after, 0});
                m.Do(spv::OpBranchConditional, {condition, body, after});
                m.Label(body);
            }
            EmitBlock(block);
            if (block.end == Block::End::Jump) {
                StoreBlockValues();
                m.Store(reached[successors[i][0]], m.ConstBool(true));
            } else if (block.end == Block::End::Branch) {
                const Id taken = BranchCondition(block.condition);
                StoreBlockValues();
                const Id target = reached[successors[i][0]], otherwise = reached[successors[i][1]];
                m.Store(target, BoolOr(m.Load(t_bool_, target), taken));
                m.Store(otherwise, BoolOr(m.Load(t_bool_, otherwise), BoolNot(taken)));
            }
            if (i != p_.entry) {
                m.Do(spv::OpBranch, {after});
                m.Label(after);
            }
        }
        return true;
    }

    // The blocks as the cases of a switch inside a loop; `next` says which one runs.
    void EmitDispatch() {
        std::map<u64, u32> index_of;
        for (size_t i = 0; i < p_.blocks.size(); ++i) {
            index_of[p_.blocks[i].address] = static_cast<u32>(i);
        }
        const Id next = m.Local(t_uint_, Cu(static_cast<u32>(p_.entry)));
        // A program whose loop count comes from data that is wrong (data another program was to
        // write, say) must not hang the card: the loop gives up after kMostTurns blocks.
        const Id turns = m.Local(t_uint_, Cu(0));
        const Id head = m.NewId(), dispatch = m.NewId(), resume = m.NewId(), exit = m.NewId();
        const Id after_switch = m.NewId(), stray = m.NewId();
        std::vector<Id> labels(p_.blocks.size());
        for (Id& label : labels) {
            label = m.NewId();
        }
        m.Do(spv::OpBranch, {head});
        m.Label(head);
        m.Do(spv::OpLoopMerge, {exit, resume, 0});
        m.Do(spv::OpBranch, {dispatch});
        m.Label(dispatch);
        std::vector<u32> cases = {m.Load(t_uint_, next), stray};
        for (size_t i = 0; i < labels.size(); ++i) {
            cases.push_back(static_cast<u32>(i));
            cases.push_back(labels[i]);
        }
        m.Do(spv::OpSelectionMerge, {after_switch, 0});
        m.Do(spv::OpSwitch, cases);
        for (size_t i = 0; i < p_.blocks.size(); ++i) {
            const Block& block = p_.blocks[i];
            m.Label(labels[i]);
            EmitBlock(block);
            if (block.end == Block::End::Stop) {
                m.Do(spv::OpBranch, {exit});
                continue;
            }
            const auto target = index_of.find(block.target);
            const auto otherwise = index_of.find(block.otherwise);
            if (target == index_of.end() ||
                (block.end == Block::End::Branch && otherwise == index_of.end())) {
                if (error_.empty()) {
                    error_ = "a branch leaves the program";
                }
                m.Do(spv::OpBranch, {exit});
                continue;
            }
            if (block.end == Block::End::Jump) {
                m.Store(next, Cu(target->second));
            } else {
                m.Store(next, Sel(BranchCondition(block.condition), Cu(target->second),
                                  Cu(otherwise->second)));
            }
            StoreBlockValues();
            m.Do(spv::OpBranch, {after_switch});
        }
        m.Label(stray);
        m.Do(spv::OpBranch, {exit});
        m.Label(after_switch);
        const Id turn = Add(m.Load(t_uint_, turns), Cu(1));
        m.Store(turns, turn);
        const Id go_on = m.NewId();
        m.Do(spv::OpBranchConditional, {Cmp(spv::OpUGreaterThan, turn, Cu(kMostTurns)), exit, go_on});
        m.Label(go_on);
        m.Do(spv::OpBranch, {resume});
        m.Label(resume);
        m.Do(spv::OpBranch, {head});
        m.Label(exit);
    }

    Id Compose(const Id* slot) {
        Id parts[4];
        for (u32 i = 0; i < 4; ++i) {
            parts[i] = AsF(m.Load(t_uint_, slot[i]));
        }
        return m.Op(spv::OpCompositeConstruct, t_vec4_, {parts[0], parts[1], parts[2], parts[3]});
    }

    void WriteVertexOutputs() {
        const Id position = Compose(position_);
        m.Store(position_out_, position);
        if (clip_out_ != 0) { // the user clip plane (ShaderConstants::clip_plane): its distance, in clip space
            Id plane[4];
            for (u32 i = 0; i < 4; ++i) {
                plane[i] = AsF(PushedWord(7, i));
            }
            const Id plane_vector = m.Op(spv::OpCompositeConstruct, t_vec4_, {plane[0], plane[1], plane[2], plane[3]});
            const Id distance = m.Op(spv::OpDot, t_float_, {plane_vector, position});
            m.Store(m.Op(spv::OpAccessChain, m.Pointer(spv::StorageClassOutput, t_float_), {clip_out_, Cu(0)}), distance);
        }
        for (u32 n = 0; n < 32; ++n) {
            if ((parameters_ & (1u << n)) != 0) {
                const Id out = m.Global(t_vec4_, spv::StorageClassOutput);
                m.Decorate(out, spv::DecorationLocation, {n});
                m.Store(out, Compose(parameter_[n]));
            }
        }
    }

    void WritePixelOutputs() {
        if (discarded_ != 0) {
            const Id stop = m.NewId(), go_on = m.NewId();
            const Id discarded = m.Load(t_bool_, discarded_);
            m.Do(spv::OpSelectionMerge, {go_on, 0});
            m.Do(spv::OpBranchConditional, {discarded, stop, go_on});
            m.Label(stop);
            m.Do(spv::OpTerminateInvocation, {});
            m.Label(go_on);
        }
        if (depth_ != 0) {
            const Id out = m.Global(t_float_, spv::StorageClassOutput);
            m.Decorate(out, spv::DecorationBuiltIn, {spv::BuiltInFragDepth});
            m.Store(out, AsF(m.Load(t_uint_, depth_)));
        }
        if (setup_->debug_attribute != 0 || setup_->debug_register != 0) {
            // gpu_debug_ps: values the vertex program handed over for this pixel, or registers as
            // the program left them, readable at any size (the colour target holds 16-bit floats);
            // 4096 marks the pixels it wrote.
            Id values[3];
            if (setup_->debug_register != 0) {
                for (u32 i = 0; i < 3; ++i) {
                    values[i] = setup_->debug_at != 0 ? AsF(m.Load(t_uint_, DebugValue(i)))
                                                      : AsF(V((setup_->debug_register - 1 + i) & 0xFF));
                }
                if (setup_->debug_at != 0 && setup_->debug_end_register != 0) {
                    values[2] = AsF(V((setup_->debug_end_register - 1) & 0xFF));
                }
            } else {
                const u32 location = setup_->input_control[(setup_->debug_attribute - 1) & 31] & 0x1F;
                if (input_[location] == 0) {
                    input_[location] = m.Global(t_vec4_, spv::StorageClassInput);
                    m.Decorate(input_[location], spv::DecorationLocation, {location});
                }
                const Id value = m.Load(t_vec4_, input_[location]);
                for (u32 i = 0; i < 3; ++i) {
                    values[i] = m.Op(spv::OpCompositeExtract, t_float_, {value, i});
                }
            }
            Id parts[3];
            for (u32 i = 0; i < 3; ++i) {
                const Id x = values[i];
                const Id size = FloatExt(GLSLstd450Log2, FBin(spv::OpFAdd, FloatExt(GLSLstd450FAbs, x), Cf(1.0f)));
                parts[i] = m.Op(spv::OpSelect, t_float_, {Cmp(spv::OpFOrdLessThan, x, Cf(0.0f)),
                                                          m.Op(spv::OpFNegate, t_float_, {size}), size});
            }
            const Id out = m.Global(t_vec4_, spv::StorageClassOutput);
            m.Decorate(out, spv::DecorationLocation, {0});
            m.Store(out, m.Op(spv::OpCompositeConstruct, t_vec4_, {parts[0], parts[1], parts[2], Cf(4096.0f)}));
            targets_ = 1;
            return;
        }
        if (setup_->dual_source != 0) {
            // Two-colour blending of target 0: the export to target 1 is the second colour of the
            // blend (output 0, index 1). A program that exports none gives zero.
            const bool second = (targets_ & 2) != 0;
            targets_ &= setup_->targets & 1;
            if ((targets_ & 1) != 0) {
                const Id out = m.Global(t_vec4_, spv::StorageClassOutput);
                m.Decorate(out, spv::DecorationLocation, {0});
                m.Decorate(out, spv::DecorationIndex, {0});
                m.Store(out, Compose(target_[0]));
                const Id other = m.Global(t_vec4_, spv::StorageClassOutput);
                m.Decorate(other, spv::DecorationLocation, {0});
                m.Decorate(other, spv::DecorationIndex, {1});
                m.Store(other, second ? Compose(target_[1]) : m.Op(spv::OpCompositeConstruct, t_vec4_,
                                                                   {Cf(0.0f), Cf(0.0f), Cf(0.0f), Cf(0.0f)}));
            }
            return;
        }
        targets_ &= setup_->targets;
        for (u32 n = 0; n < 8; ++n) {
            if ((targets_ & (1u << n)) != 0) {
                const Id out = m.Global(t_vec4_, spv::StorageClassOutput);
                m.Decorate(out, spv::DecorationLocation, {n});
                m.Store(out, Compose(target_[n]));
            }
        }
    }

    // What the registers hold when the program starts.
    void WritePrologue() {
        m.SelectPrologue(true);
        float_view_.clear();
        const u32 user_data = stage_ == Stage::Pixel ? 3 : 0;
        for (u32 n = 0; n < 16; ++n) {
            if (scalar_[n] != 0) {
                m.Store(scalar_[n], PushedWord(user_data, n));
            }
        }
        if (scalar_[kExec] != 0) {
            m.Store(scalar_[kExec], Cu(1));
        }
        if (stage_ == Stage::Vertex) {
            if (vector_[0] != 0) {
                const Id index = m.Global(t_int_, spv::StorageClassInput);
                m.Decorate(index, spv::DecorationBuiltIn, {spv::BuiltInVertexIndex});
                m.Store(vector_[0], AsU(m.Load(t_int_, index)));
            }
            if (vector_[1] != 0 || vector_[2] != 0 || vector_[3] != 0) {
                const Id index = m.Global(t_int_, spv::StorageClassInput);
                m.Decorate(index, spv::DecorationBuiltIn, {spv::BuiltInInstanceIndex});
                const Id instance = AsU(m.Load(t_int_, index));
                for (u32 n = 1; n <= 3; ++n) {
                    if (vector_[n] != 0) {
                        m.Store(vector_[n], instance);
                    }
                }
            }
        } else if (stage_ == Stage::Pixel) {
            WritePixelInputs();
        } else {
            // A thread's place in its group in v0..v2; the group's number along each axis the
            // program asked for, in the scalar registers after the user data.
            const Id t_uvec3 = m.Vector(t_uint_, 3);
            const auto built_in = [&](spv::BuiltIn which) {
                const Id input = m.Global(t_uvec3, spv::StorageClassInput);
                m.Decorate(input, spv::DecorationBuiltIn, {static_cast<u32>(which)});
                return m.Load(t_uvec3, input);
            };
            if (vector_[0] != 0 || vector_[1] != 0 || vector_[2] != 0) {
                const Id place = built_in(spv::BuiltInLocalInvocationId);
                for (u32 n = 0; n < 3; ++n) {
                    if (vector_[n] != 0) {
                        m.Store(vector_[n], m.Op(spv::OpCompositeExtract, t_uint_, {place, n}));
                    }
                }
            }
            Id group = 0;
            u32 reg = compute_->first_system_register;
            for (u32 axis = 0; axis < 3; ++axis) {
                if (((compute_->group_number_axes >> axis) & 1) == 0) {
                    continue;
                }
                if (scalar_[reg & 127] != 0) {
                    if (group == 0) {
                        group = built_in(spv::BuiltInWorkgroupId);
                    }
                    m.Store(scalar_[reg & 127], m.Op(spv::OpCompositeExtract, t_uint_, {group, axis}));
                }
                ++reg;
            }
            if (group_votes_ != 0) { // GroupAny: the three vote words start cleared, before anyone votes
                const Id word_pointer = m.Pointer(spv::StorageClassWorkgroup, t_uint_);
                const Id slot = m.Ext(GLSLstd450UMin, t_uint_, {LaneId(), Cu(2)});
                m.Do(spv::OpAtomicStore, {m.Op(spv::OpAccessChain, word_pointer, {group_votes_, slot}), Cu(2), Cu(0), Cu(0)});
                m.Do(spv::OpControlBarrier, {Cu(2), Cu(2), Cu(0x108)});
            }
        }
        m.SelectPrologue(false);
    }

    // What the rasteriser hands a pixel program, in the order of the layout bits: seven sets of
    // barycentric weights (two registers each, three for the fourth), then single values. The
    // weights are not provided: interpolation is done by the card (EmitInterp).
    void WritePixelInputs() {
        static constexpr u8 kRegisters[16] = {2, 2, 2, 3, 2, 2, 2, 1, 1, 1, 1, 1, 1, 1, 1, 1};
        Id coordinate = 0;
        const auto position = [&](u32 component) {
            if (coordinate == 0) {
                coordinate = m.Load(t_vec4_, FragCoordInput());
            }
            return m.Op(spv::OpCompositeExtract, t_float_, {coordinate, component});
        };
        u32 reg = 0;
        for (u32 bit = 0; bit < 16; ++bit) {
            if (((setup_->input_layout >> bit) & 1) == 0) {
                continue;
            }
            if (bit >= 8 && vector_[reg & 255] != 0) {
                Id value = 0;
                switch (bit) {
                case 8: value = AsU(position(0)); break;
                case 9: value = AsU(position(1)); break;
                case 10: value = AsU(position(2)); break;
                case 11: value = AsU(FBin(spv::OpFDiv, Cf(1.0f), position(3))); break; // w itself
                case 12: {
                    const Id input = m.Global(t_bool_, spv::StorageClassInput);
                    m.Decorate(input, spv::DecorationBuiltIn, {spv::BuiltInFrontFacing});
                    value = Bit(m.Load(t_bool_, input));
                    break;
                }
                case 15: // the pixel's place as integers: x in the low half, y in the high half
                    value = Or(m.Op(spv::OpConvertFToU, t_uint_, {position(0)}),
                               Shl(m.Op(spv::OpConvertFToU, t_uint_, {position(1)}), Cu(16)));
                    break;
                default: break; // sample number and coverage: one sample, number zero
                }
                if (value != 0) {
                    m.Store(vector_[reg & 255], value);
                }
            }
            reg += kRegisters[bit];
        }
    }

    const Program& p_;
    const Stage stage_;
    const bool capture_;
    const PixelSetup* const setup_;
    const ComputeSetup* const compute_;
    bool votes_declared_ = false;
    const u8* kinds_;
    Spirv::Module m;
    Id t_void_ = 0, t_bool_ = 0, t_uint_ = 0, t_int_ = 0, t_float_ = 0, t_vec2_ = 0, t_vec4_ = 0, t_uvec4_ = 0;
    Id image_type_ = 0, sampler_type_ = 0, sampled_image_type_ = 0, textures_ = 0, samplers_ = 0;
    Id integer_image_type_ = 0, integer_textures_ = 0;
    Id written_type_ = 0, written_ = 0, shared_ = 0, t_double_ = 0;
    Id volume_image_type_ = 0, volume_sampled_type_ = 0, volume_textures_ = 0;
    u32 shared_words_ = 0;
    std::vector<u8> stored_;
    Id input_[32] = {}, target_[8][4] = {}, discarded_ = 0, depth_ = 0;
    u32 targets_ = 0;
    Id memory_ = 0, memory_word_pointer_ = 0, constants_ = 0, constant_pointer_ = 0;
    Id memory_type_ = 0, host_memory_ = 0, written_flags_ = 0, written_lines_ = 0, t_byte_ = 0, byte_pointer_ = 0;
    const std::vector<BufferWords>* known_buffers_ = nullptr;
    Id global_store_ = 0;
    Id helper_invocation_ = 0;
    Id frag_coord_ = 0; // FragCoordInput
    Id debug_values_[3] = {}; // gpu_debug_cs (DebugValue)
    std::map<u32, Id> lane_slots_; // (vector register << 8 | lane) -> the variable standing for it
    Id position_out_ = 0, read_word_ = 0, load_element_ = 0, mul_extended_type_ = 0;
    Id scalar_[128] = {}, vector_[256] = {}, scc_ = 0;
    // Of the block being written: the registers' current values, and which ones changed.
    Id scalar_value_[128] = {}, vector_value_[256] = {}, scc_value_ = 0, active_ = 0;
    bool scalar_dirty_[128] = {}, vector_dirty_[256] = {}, scc_dirty_ = false;
    std::map<Id, Id> float_view_;
    Id position_[4] = {}, parameter_[32][4] = {};
    Id clip_out_ = 0; // vertex: gl_ClipDistance[1]
    u32 parameters_ = 0;
    bool exec_dynamic_ = false;
    u32 linear_attributes_ = 0;     // pixel programs: bit n = attribute n is interpolated straight on the screen
    bool attribute_held_[256] = {}; // pixel programs: the register holds an interpolated attribute, untouched
    u32 conversion_source_ = ~0u;   // the vector register the one-operand instruction being emitted reads
    Id also_needed_ = 0; // a second condition for the writes WhenActive guards (0 = none)
    bool reads_textures_ = false;
    bool stores_formatted_ = false;
    bool uses_address_ = false; // Translation::uses_address
    Id group_votes_ = 0, vote_turn_ = 0; // GroupAny
    Id lane_input_ = 0; // LocalInvocationIndex (LaneId)
    std::string error_;
    std::string flow_note_; // EmitStructured: why it could not lay the flow out (EmitDispatch then)
};

} // namespace

GraphicsCodeUse InspectGraphicsCode(const CodeImage& image, s32 call_register) {
    u32 user_data[16] = {};
    if (image.next != nullptr) {
        if (call_register < 0 || call_register > 14) {
            return {};
        }
        user_data[call_register] = static_cast<u32>(image.next->address);
        user_data[call_register + 1] = static_cast<u32>(image.next->address >> 32);
    }
    const CodeImage* saved = t_code_image;
    SetCodeImage(&image);
    Program program;
    const bool bounded = Discover(image.address, image.next != nullptr ? user_data : nullptr, &program, true) &&
                         program.call_register == call_register;
    GraphicsCodeUse use;
    if (bounded) {
        use = {true, FetchLinkIsRead(program), false};
        for (const Block& block : program.blocks) {
            for (const Inst& in : block.insts) {
                if (in.format == Format::Sop1 && ((in.w0 >> 8) & 0xFF) == Sop1::kSGetpcB64) {
                    if (ImageAt(in.address, 4) == &image) {
                        use.program_address = true;
                    } else {
                        use.routine_address = true;
                    }
                }
            }
        }
    }
    SetCodeImage(saved);
    return use;
}

Translation TranslateVertexProgram(u64 program, const u32 user_data[16], bool capture_position,
                                   const std::vector<BufferWords>* known_buffers, const u8* texture_kinds) {
    Translation out;
    Program discovered;
    if (!Discover(program, user_data, &discovered)) {
        out.error = discovered.error;
        return out;
    }
    out.call_register = discovered.call_register;
    out.call_target = discovered.call_target;
    out.instructions = discovered.instructions;
    out.blocks = static_cast<u32>(discovered.blocks.size());
    Emitter emitter(discovered, capture_position, nullptr);
    emitter.SetKnownBuffers(known_buffers);
    emitter.SetVertexKinds(texture_kinds);
    out.ok = emitter.Run(&out);
    return out;
}

VertexLayout AnalyzeVertexProgram(u64 program, const u32 user_data[16], CodeSnapshot* code) {
    VertexLayout layout;
    Program discovered;
    if (code != nullptr) {
        *code = {};
    }
    layout.ok = Discover(program, user_data, &discovered, false, code);
    layout.call_register = discovered.call_register;
    layout.call_target = discovered.call_target;
    layout.resources = std::move(discovered.resources);
    if (code != nullptr) {
        // The description is also used for the graphics translation cache.
        DescriptionHash(program, code);
        code->Finish();
    }
    return layout;
}

ProgramInfo AnalyzeProgram(u64 program, CodeSnapshot* code) {
    ProgramInfo info;
    Program discovered;
    discovered.stage = Stage::Pixel;
    if (code != nullptr) {
        *code = {};
    }
    if (Discover(program, nullptr, &discovered, false, code)) {
        info.ok = true;
        info.resources = std::move(discovered.resources);
        info.uses = std::move(discovered.uses);
        info.writes_memory = discovered.writes_memory;
        info.uses_global_store = discovered.uses_global_store;
        info.attributes = discovered.attributes;
        info.instructions = discovered.instructions;
        info.hash = DescriptionHash(program, code);
    } else {
        info.error = discovered.error;
    }
    if (code != nullptr) {
        code->Finish();
    }
    return info;
}

namespace {

// The loaded words of every load of `resources`, one after the other (kept from call to call: this
// runs for every draw, and allocating each time was a good part of its cost).
struct LoadedWords {
    std::vector<u32> pool;
    std::vector<std::pair<size_t, size_t>> loaded; // per load: first word in pool, count
    std::vector<u64> addresses;                    // per load: where it reads
    const u32* user_data = nullptr;

    // The words a reference starts in, when `count` of them are there.
    const u32* Words(s16 load, u16 word, u32 count) const {
        const u32* source = load < 0 ? user_data : pool.data() + loaded[load].first;
        const size_t available = load < 0 ? 16 : loaded[load].second;
        return word + count <= available ? source + word : nullptr;
    }

    // False when a pointer is not where a load expects it.
    bool Load(const ProgramResources& resources, const u32 data[16]) {
        user_data = data;
        pool.clear();
        loaded.clear();
        addresses.clear();
        for (size_t i = 0; i < resources.loads.size(); ++i) {
            const ProgramResources::Load& load = resources.loads[i];
            const u32* pointer = Words(load.parent, load.word, 2);
            if (pointer == nullptr) {
                return false;
            }
            const u64 address =
                ((pointer[0] | (static_cast<u64>(pointer[1]) << 32)) & 0xFFFFFFFFFFFCull) + load.offset;
            // A pointer that leads nowhere belongs to something this draw does not use: its words
            // read as zero, and a descriptor of zeros is no texture.
            const size_t first = pool.size();
            pool.resize(first + load.words, 0); // may move the pool: `pointer` is not used after this
            loaded.emplace_back(first, load.words);
            addresses.push_back(address);
            if (Readable(address, 4ull * load.words)) {
                std::memcpy(pool.data() + first, reinterpret_cast<const void*>(address), 4ull * load.words);
            }
        }
        return true;
    }
};

} // namespace

bool ReadResources(const ProgramResources& resources, const u32 user_data[16],
                        std::vector<TextureWords>* textures, std::vector<SamplerWords>* samplers,
                        std::vector<std::array<u32, 4>>* written, std::vector<u64>* texture_addresses) {
    thread_local LoadedWords loaded;
    if (!loaded.Load(resources, user_data)) {
        return false;
    }
    const auto words = [&](s16 load, u16 word, u32 count) { return loaded.Words(load, word, count); };
    textures->clear();
    samplers->clear();
    if (texture_addresses) {
        texture_addresses->clear();
    }
    for (const ProgramResources::Ref& ref : resources.textures) {
        const u32* source = words(ref.load, ref.word, 8);
        if (source == nullptr) {
            return false;
        }
        std::memcpy(textures->emplace_back().w, source, sizeof(TextureWords));
        if (texture_addresses) {
            // A descriptor in the user-data registers has no guest memory address.
            texture_addresses->push_back(ref.load < 0 ? 0 : loaded.addresses[ref.load] + 4ull * ref.word);
        }
    }
    for (const ProgramResources::Ref& ref : resources.samplers) {
        const u32* source = words(ref.load, ref.word, 4);
        if (source == nullptr) {
            return false;
        }
        std::memcpy(samplers->emplace_back().w, source, sizeof(SamplerWords));
    }
    if (written != nullptr) {
        written->clear();
        for (const ProgramResources::Ref& ref : resources.written_buffers) {
            const u32* source = words(ref.load, ref.word, 4);
            if (source == nullptr) {
                return false;
            }
            std::memcpy(written->emplace_back().data(), source, 16);
        }
    }
    return true;
}

bool ReadPlaces(const ProgramResources& resources, const u32 user_data[16],
                std::vector<std::pair<u64, u64>>* places) {
    places->clear();
    thread_local LoadedWords loaded;
    if (resources.read_unknown || !loaded.Load(resources, user_data)) {
        return false;
    }
    for (size_t i = 0; i < resources.loads.size(); ++i) {
        places->push_back({loaded.addresses[i], 4ull * resources.loads[i].words});
    }
    for (const auto* list : {&resources.read_buffers, &resources.scalar_buffers, &resources.written_buffers}) {
        for (const ProgramResources::Ref& ref : *list) {
            const u32* w = loaded.Words(ref.load, ref.word, 4);
            if (w == nullptr) {
                return false;
            }
            // The GPU checks every access against word 2: the number of elements when there is a
            // stride, else the size in bytes; a buffer access adds at most a 12-bit offset more.
            const u64 base = w[0] | (static_cast<u64>(w[1] & 0xFFFF) << 32);
            const u32 stride = (w[1] >> 16) & 0x3FFF;
            u64 bytes = stride != 0 ? static_cast<u64>(stride) * w[2] : w[2];
            // A size beyond 256 MiB says "no limit" rather than how much is read: as the scan of
            // the user data (TouchFrom), 64 KiB from its start.
            bytes = bytes > (256ull << 20) ? 0x10000 : bytes + (stride != 0 ? 0x1000 : 0);
            if (bytes != 0) {
                places->push_back({base, bytes});
            }
        }
    }
    return true;
}

void SetStructuredFlow(bool structured) {
    g_structured_flow = structured;
}

void SetNoExecSelect(bool on) {
    g_no_exec_select = on;
}

void SetLineFlags(bool on) {
    g_line_flags = on;
}

void SetClipDistance(bool on) {
    g_clip_distance = on;
}

bool ClipDistance() {
    return g_clip_distance;
}

void SetVertexStores(bool on) {
    g_vertex_stores = on;
}

bool VertexStores() {
    return g_vertex_stores;
}

void CodeSnapshot::Remember(u64 address, const void* data, size_t size) {
    if (data == nullptr) {
        unreadable_.emplace_back(address, size);
        return;
    }
    const auto* bytes = static_cast<const u8*>(data);
    if (!ranges_.empty()) {
        Range& last = ranges_.back();
        if (address >= last.address && address - last.address < last.bytes.size()) {
            const size_t overlap = last.bytes.size() - (address - last.address);
            if (overlap < size) {
                last.bytes.insert(last.bytes.end(), bytes + overlap, bytes + size);
            }
            return;
        }
    }
    ranges_.push_back(Range{address, std::vector<u8>(bytes, bytes + size)});
}

void CodeSnapshot::Finish() {
    if (ranges_.size() < 2) {
        return;
    }
    std::sort(ranges_.begin(), ranges_.end(), [](const Range& a, const Range& b) {
        return a.address < b.address;
    });
    size_t kept = 0;
    for (size_t n = 1; n < ranges_.size(); ++n) {
        Range& previous = ranges_[kept];
        Range& next = ranges_[n];
        const u64 offset = next.address - previous.address;
        if (offset < previous.bytes.size()) {
            const size_t overlap = previous.bytes.size() - offset;
            if (overlap < next.bytes.size()) {
                previous.bytes.insert(previous.bytes.end(), next.bytes.begin() + overlap, next.bytes.end());
            }
        } else if (++kept != n) {
            ranges_[kept] = std::move(next);
        }
    }
    ranges_.resize(kept + 1);
}

namespace {
u64 g_code_epoch = 1;
}

void NextCodeEpoch() {
    ++g_code_epoch;
}

bool CodeSnapshot::MatchesGuest() const {
    if (matched_epoch_ == g_code_epoch) {
        return true;
    }
    for (const Range& range : ranges_) {
        if (!Kernel::Memory::Readable(range.address, range.bytes.size()) ||
            std::memcmp(range.bytes.data(), reinterpret_cast<const void*>(range.address), range.bytes.size()) != 0) {
            return false;
        }
    }
    for (const auto& [address, bytes] : unreadable_) {
        if (Kernel::Memory::Readable(address, bytes)) {
            return false;
        }
    }
    matched_epoch_ = g_code_epoch;
    return true;
}

std::vector<CodeImage> CodeSnapshot::Images() const {
    std::vector<CodeImage> images;
    images.reserve(ranges_.size());
    for (const Range& range : ranges_) {
        images.push_back(CodeImage{range.address, range.bytes.data(), range.bytes.size(),
                                  images.empty() ? nullptr : &images.back()});
    }
    return images;
}

void SetCodeImage(const CodeImage* image) {
    t_code_image = image;
}

void SetSalt(u32 salt) {
    g_salt = salt;
}

Translation TranslateComputeProgram(u64 program, const ComputeSetup& setup) {
    Translation out;
    Program discovered;
    discovered.stage = Stage::Compute;
    discovered.start = program;
    if (!Discover(program, nullptr, &discovered)) {
        out.error = discovered.error;
        return out;
    }
    out.instructions = discovered.instructions;
    out.blocks = static_cast<u32>(discovered.blocks.size());
    Emitter emitter(discovered, false, nullptr, &setup);
    out.ok = emitter.Run(&out);
    return out;
}

Translation TranslatePixelProgram(u64 program, const PixelSetup& setup) {
    Translation out;
    Program discovered;
    discovered.stage = Stage::Pixel;
    discovered.start = program; // gpu_debug_ps with gpu_debug_at
    if (!Discover(program, nullptr, &discovered)) {
        out.error = discovered.error;
        return out;
    }
    out.instructions = discovered.instructions;
    out.blocks = static_cast<u32>(discovered.blocks.size());
    Emitter emitter(discovered, false, &setup);
    out.ok = emitter.Run(&out);
    return out;
}

} // namespace Gcn
