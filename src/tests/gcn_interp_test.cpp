// SPDX-License-Identifier: GPL-3.0-or-later
// The compute side of the interpreter (gcn_interp.cpp, RunComputeThread), on hand-assembled
// programs: the registers a thread starts with, the end of a program, what a lone thread cannot
// do (a barrier), the memory a compute run reads (its own copy of the game's pages), the buffer
// stores it keeps apart from the game, how its values depend on float rounding, and the threads
// that talk to each other through memory.
// Build: .\tools\check.ps1 -Exe out\t\gcn_interp_test.exe src\tests\gcn_interp_test.cpp src\gpu\gcn_interp.cpp
#include <bit>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <vector>

#include <windows.h>

#include "gpu/gcn_interp.h"
#include "gpu/gcn_opcodes.h"
#include "kernel/memory.h"

// The game's memory for these tests: one block, all of it mapped.
namespace {
u8* g_block = nullptr;
constexpr u64 kBlockBytes = 64 * 1024;
} // namespace

namespace Kernel::Memory {
bool Find(u64 address, Mapping* out) {
    const u64 base = reinterpret_cast<u64>(g_block);
    if (address < base || address >= base + kBlockBytes) {
        return false;
    }
    *out = Mapping{};
    out->address = base;
    out->size = kBlockBytes;
    return true;
}
} // namespace Kernel::Memory

namespace {

int g_failures = 0;

void Expect(bool ok, const char* what) {
    std::printf("%s: %s\n", ok ? "ok  " : "FAIL", what);
    g_failures += ok ? 0 : 1;
}

using Code = std::vector<u32>;

Code Join(std::initializer_list<Code> parts) {
    Code all;
    for (const Code& part : parts) {
        all.insert(all.end(), part.begin(), part.end());
    }
    return all;
}

// Encodings (GCN, as gcn_opcodes.h numbers them). Operands: 0..103 scalar registers, 126 EXEC,
// 128 + n the integer n, 193 the integer -1, 242 the float 1.0, 255 a constant in the next word,
// 256 + n vector register n.
constexpr u32 kZero = 128, kMinusOne = 193, kOneFloat = 242, kLiteral = 255, kExecReg = 126;
constexpr u32 V(u32 n) { return 256 + n; }
constexpr u32 Int(u32 n) { return 128 + n; }

u32 Sopp(u32 op, s16 offset = 0) { return 0xBF800000u | (op << 16) | static_cast<u16>(offset); }
u32 SopcLiteral(u32 op, u32 sreg) { return 0xBF000000u | (op << 16) | (255u << 8) | sreg; }
u32 SopcInline(u32 op, u32 sreg, u32 small) { return 0xBF000000u | (op << 16) | ((128u + small) << 8) | sreg; }
u32 Sop1(u32 op, u32 sdst, u32 ssrc0) { return 0xBE800000u | (sdst << 16) | (op << 8) | ssrc0; }
u32 SLoadDword(u32 sdst, u32 sbase_pair, u32 dword_offset) { // the offset field has 8 bits
    return (0b11000u << 27) | (Gcn::Smrd::kSLoadDword << 22) | (sdst << 15) | ((sbase_pair / 2) << 9) | (1u << 8) |
           dword_offset;
}
// The same with no immediate offset and offset 255: the next word is a literal, the offset in words.
u32 SLoadDwordLiteral(u32 sdst, u32 sbase_pair) {
    return (0b11000u << 27) | (Gcn::Smrd::kSLoadDword << 22) | (sdst << 15) | ((sbase_pair / 2) << 9) | 255u;
}
u32 Vop1(u32 op, u32 vdst, u32 src0) { return (0b0111111u << 25) | (vdst << 17) | (op << 9) | src0; }
u32 Vop2(u32 op, u32 vdst, u32 src0, u32 vsrc1) { return (op << 25) | (vdst << 17) | (vsrc1 << 9) | src0; }
u32 Vopc(u32 op, u32 src0, u32 vsrc1) { return (0b0111110u << 25) | (op << 17) | (vsrc1 << 9) | src0; }
// A buffer instruction (MUBUF, two words), with its descriptor in s[4:7] and no scalar offset.
Code Mubuf(u32 op, u32 vdata, u32 offset, u32 vaddr = 0, bool index = false, bool add_offset = false) {
    const u32 w0 = (0b111000u << 26) | (op << 18) | (index ? 1u << 13 : 0) | (add_offset ? 1u << 12 : 0) |
                   (offset & 0xFFF);
    const u32 w1 = (kZero << 24) | (1u << 16) | (vdata << 8) | vaddr;
    return {w0, w1};
}
// A buffer atomic (MUBUF), descriptor in s[4:7]; `glc`: the old value comes back in vdata.
Code MubufAtomic(u32 op, u32 vdata, u32 offset, bool glc, u32 vaddr = 0, bool add_offset = false) {
    Code code = Mubuf(op, vdata, offset, vaddr, false, add_offset);
    code[0] |= glc ? 1u << 14 : 0;
    return code;
}
constexpr u32 kUnknown = 0xC8000000u;    // an interpolation instruction: never in compute programs
constexpr u32 kCmpxEqU32 = 0xD2;         // v_cmpx_eq_u32: the compare result goes to EXEC too
const u32 kEnd = Sopp(Gcn::Sopp::kSEndpgm);
const u32 kAllOn = Sop1(Gcn::Sop1::kSMovB64, kExecReg, kMinusOne); // the lane on again

// Puts `code` at the start of the block and returns its address.
u64 Place(const Code& code) {
    std::memcpy(g_block, code.data(), code.size() * 4);
    return reinterpret_cast<u64>(g_block);
}

Gcn::ComputeMemory MemoryOfBlock() {
    Gcn::ComputeMemory memory;
    memory.low = reinterpret_cast<u64>(g_block);
    memory.high = memory.low + kBlockBytes;
    return memory;
}

// A buffer descriptor in s[4:7]: base address, stride, count (elements with a stride, else
// bytes); formats and component selects stay zero.
void Describe(Gcn::ComputeRun& run, u64 base, u32 stride, u32 count) {
    run.user_data[4] = static_cast<u32>(base);
    run.user_data[5] = static_cast<u32>((base >> 32) & 0xFFF) | (stride << 16);
    run.user_data[6] = count;
    run.user_data[7] = 0;
}

// Runs threads 0..count-1 of group 0, one after another (thread n is writer n); the first status
// that is not Ok, else Ok.
Gcn::RunStatus RunThreads(const Gcn::ComputeRun& run, Gcn::ComputeMemory& memory, u32 count) {
    const u32 group[3] = {0, 0, 0};
    for (u32 n = 0; n < count; ++n) {
        const u32 thread[3] = {n, 0, 0};
        const Gcn::RunReport report = Gcn::RunComputeThread(run, group, thread, n, memory);
        if (report.status != Gcn::RunStatus::Ok) {
            return report.status;
        }
    }
    return Gcn::RunStatus::Ok;
}

// The run's write at `address`, or null.
const Gcn::ComputeMemory::Word* Written(const Gcn::ComputeMemory& memory, u64 address) {
    const auto found = memory.written.find(address);
    return found == memory.written.end() ? nullptr : &found->second;
}

bool WordIs(const Gcn::ComputeMemory& memory, u64 address, u32 value, Gcn::Rounding rounding) {
    const Gcn::ComputeMemory::Word* word = Written(memory, address);
    return word != nullptr && word->value == value && word->rounding == rounding;
}

struct BokehImages {
    u32 x = 0;
    u32 loads = 0, gathers = 0, stores = 0;
    u32 colour[4] = {};
};

bool AccessBokehImage(void* context, const Gcn::PixelImageAccess& access, u32 (&rgba)[4]) {
    auto& images = *static_cast<BokehImages*>(context);
    const auto bits = [](float value) { return std::bit_cast<u32>(value); };
    const u32 (&xy)[3] = access.coordinates;
    switch (access.op) {
    case Gcn::PixelImageOp::LoadMip:
        ++images.loads;
        if (access.image[0] != 1 || access.mask != 15 || xy[0] != images.x || xy[1] != 7 || xy[2] != 0) {
            return false;
        }
        rgba[0] = rgba[1] = rgba[2] = bits(images.x == 3 ? 2.0f : 1.0f);
        rgba[3] = bits(images.x == 4 ? 0.0f : 0.25f);
        return true;
    case Gcn::PixelImageOp::GatherLz:
        ++images.gathers;
        if (access.image[0] != 2 || access.sampler[0] != 4 || access.mask != 1 || xy[0] != bits(0.25f) ||
            xy[1] != bits(0.75f)) {
            return false;
        }
        for (u32& word : rgba) {
            word = bits(images.x == 5 ? 2.0f : 0.0f);
        }
        return true;
    case Gcn::PixelImageOp::Store:
        if (access.image[0] != 3 || access.mask != 15 || xy[0] != images.x || xy[1] != 7) {
            return false;
        }
        ++images.stores;
        std::memcpy(images.colour, rgba, sizeof(rgba));
        return true;
    default: return false;
    }
}

void CheckBokeh(const char* path) {
    // The fixture is extracted from an installed pack by the offline test runner.
    FILE* file = std::fopen(path, "rb");
    const size_t size = file != nullptr ? std::fread(g_block, 1, 4096, file) : 0;
    if (file != nullptr) {
        std::fclose(file);
    }
    if (size == 0 || size == 4096 || (size & 3) != 0) {
        Expect(false, "read the packed bokeh record");
        return;
    }
    const u64 block = reinterpret_cast<u64>(g_block);
    const u64 list = block + 0x4000;
    auto* eud = reinterpret_cast<u32*>(g_block + 0x1000);
    std::memset(eud, 0, 24 * sizeof(u32));
    const u64 cb = block + 0x2000;
    const float cb_values[] = {2.0f, 0.0f, 1.0f, 0.5f, 0.125f};
    std::memcpy(reinterpret_cast<void*>(cb), cb_values, sizeof(cb_values));
    eud[0] = 2;
    eud[8] = 3;
    eud[16] = static_cast<u32>(list);
    eud[17] = static_cast<u32>(list >> 32) | (24u << 16);
    eud[18] = 8;
    eud[20] = static_cast<u32>(cb);
    eud[21] = static_cast<u32>(cb >> 32);

    Gcn::PixelRun run;
    run.program = block;
    run.user_data[0] = 1;
    run.user_data[8] = 4;
    run.user_data[12] = static_cast<u32>(reinterpret_cast<u64>(eud));
    run.user_data[13] = static_cast<u32>(reinterpret_cast<u64>(eud) >> 32);
    run.user_data[14] = 8u << 16;
    run.initial_vgprs[3] = std::bit_cast<u32>(7.5f);
    run.attributes[0][0] = 0.25f;
    run.attributes[0][1] = 0.75f;
    run.attributes[0][3] = 20.0f;
    run.image_access = AccessBokehImage;

    Gcn::ComputeMemory memory = MemoryOfBlock();
    memory.global_store = {17, 99, 2, 42};
    const auto close = [](u32 actual, float expected) {
        return std::abs(std::bit_cast<float>(actual) - expected) < 0.00002f;
    };
    for (u32 x : {2, 3, 4, 5}) {
        run.initial_vgprs[2] = std::bit_cast<u32>(static_cast<float>(x) + 0.5f);
        run.attributes[0][2] = static_cast<float>(x) + 10.0f;
        BokehImages images{x};
        run.image_context = &images;
        const Gcn::RunReport report = Gcn::RunPixelFragment(run, x, memory);
        if (report.status != Gcn::RunStatus::Ok) {
            std::printf("pixel %u: %s at +%#x\n", x, Gcn::StatusName(report.status), report.offset);
        }
        Expect(report.status == Gcn::RunStatus::Ok && images.loads == 1 && images.gathers == (x != 4) &&
                   images.stores == (x <= 3), "bokeh gates the gather and picture store");
        if (x <= 3) {
            const float residual = x == 2 ? 0.5f : 0.0f;
            Expect(close(images.colour[0], residual) && close(images.colour[1], residual) &&
                       close(images.colour[2], residual) && close(images.colour[3], 0.25f),
                   "bokeh picture store preserves alpha and removes highlight RGB");
            const float intensity = x == 2 ? 0.5f : 2.0f;
            const float expected[] = {run.attributes[0][2], 20.0f, 0.25f, intensity, intensity, intensity};
            bool matches = true;
            for (u32 i = 0; i < 6; ++i) {
                const auto* word = Written(memory, list + 24 * x + 4 * i);
                matches = matches && word != nullptr && word->writer == x && close(word->value, expected[i]);
            }
            Expect(matches, "bokeh writes both triples in the slot returned by append");
        }
    }
    Expect(memory.global_store == std::vector<u32>{17, 99, 4, 42} && memory.written.size() == 12 &&
               memory.cross_thread == 0, "bokeh appends only accepted pixels to the selected counter");
}

} // namespace

int main(int argc, char** argv) {
    // Low in the address space: a buffer descriptor holds 44 bits of address.
    g_block = static_cast<u8*>(VirtualAlloc(reinterpret_cast<void*>(0x200000000ull), kBlockBytes,
                                            MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
    if (g_block == nullptr) {
        g_block = static_cast<u8*>(VirtualAlloc(nullptr, kBlockBytes, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
    }
    if (g_block == nullptr || (reinterpret_cast<u64>(g_block) >> 44) != 0) {
        std::printf("FAIL: no test memory below 2^44\n");
        return 1;
    }
    const u64 block = reinterpret_cast<u64>(g_block);
    const u32 group[3] = {7, 8, 9}, thread[3] = {3, 4, 5};
    const u32 none[3] = {0, 0, 0};
    using Gcn::Rounding;
    using Gcn::RunStatus;
    namespace Mubufs = Gcn::Mubuf;

    { // Reading a vertex index and a scalar input marks only their words in the snapshot.
        const u64 data = block + 0x1000;
        u32* words = reinterpret_cast<u32*>(data);
        words[0] = 0x3F800000; // position x = 1.0 from a scalar load
        words[2] = 0x00010002; // two 16-bit indices
        const u32 user_data[16] = {static_cast<u32>(data), static_cast<u32>(data >> 32)};
        constexpr u32 kExportX = (0b111110u << 26) | (12u << 4) | 1u;
        const u64 program = Place({SLoadDword(4, 0, 0), Vop1(Gcn::Vop1::kVMovB32, 1, 4), kExportX, 1, kEnd});
        Gcn::ComputeMemory memory = MemoryOfBlock();
        u16 index = 0;
        float position[4];
        Expect(Gcn::ReadComputeMemory(memory, data + 10, &index, sizeof(index)) == RunStatus::Ok && index == 1,
               "vertex check traces a 16-bit index");
        Expect(Gcn::RunVertexProgram(program, user_data, index, 0, position, nullptr, nullptr, &memory).status ==
                   RunStatus::Ok && position[0] == 1.0f,
               "vertex check traces the scalar load and still exports its position");
        const auto& page = *memory.pages.at(data);
        u32 card[] = {words[0], 7, words[2]};
        Expect(page.FirstDifferentWord(card, 0) == 3, "vertex input guard ignores an unread word");
        card[2] = 0;
        Expect(page.FirstDifferentWord(card, 0) == 2, "vertex input guard catches a stale index word");
        card[0] = 0;
        Expect(page.FirstDifferentWord(card, 0) == 0, "vertex input guard catches stale shader input");
    }

    // ---- Step 2: entry, end, barrier, reads ----
    { // s_endpgm alone ends a compute thread well.
        Gcn::ComputeRun run;
        run.program = Place({kEnd});
        Gcn::ComputeMemory memory = MemoryOfBlock();
        const Gcn::RunReport report = Gcn::RunComputeThread(run, none, none, 0, memory);
        Expect(report.status == RunStatus::Ok && report.steps == 1, "s_endpgm ends the thread");
    }
    { // The registers a thread starts with: user data in s0.., the group's number along the axes
      // asked for (x and z here) from the first system register on.
        Gcn::ComputeRun run;
        run.user_data[0] = 0x12345678;
        run.group_number_axes = 0b101;
        run.first_system_register = 2;
        // Each check jumps to the unknown instruction at the end when it fails.
        const Code code = {
            SopcInline(Gcn::Sopc::kSCmpEqU32, 2, 7), Sopp(Gcn::Sopp::kSCbranchScc0, 7), // s2 == group x
            SopcInline(Gcn::Sopc::kSCmpEqU32, 3, 9), Sopp(Gcn::Sopp::kSCbranchScc0, 5), // s3 == group z
            SopcLiteral(Gcn::Sopc::kSCmpEqU32, 0), 0x12345678u,                         // s0 == user data
            Sopp(Gcn::Sopp::kSCbranchScc0, 2),
            kEnd, kEnd, kUnknown};
        run.program = Place(code);
        Gcn::ComputeMemory memory = MemoryOfBlock();
        const Gcn::RunReport report = Gcn::RunComputeThread(run, group, thread, 0, memory);
        Expect(report.status == RunStatus::Ok, "user data and the group's numbers are where the program looks");
    }
    { // A barrier: a lone thread cannot keep it, so the run says the instruction is not covered.
        Gcn::ComputeRun run;
        run.program = Place({Sopp(Gcn::Sopp::kSBarrier), kEnd});
        Gcn::ComputeMemory memory = MemoryOfBlock();
        const Gcn::RunReport report = Gcn::RunComputeThread(run, none, none, 0, memory);
        Expect(report.status == RunStatus::UnknownInstruction, "s_barrier is not run by one thread");
    }
    { // A scalar load reads the run's own copy of the page, and the copy records the read.
        const u64 data = block + 0x2000;
        std::memcpy(reinterpret_cast<void*>(data + 8), "\x44\x33\x22\x11", 4);
        Gcn::ComputeRun run;
        run.user_data[0] = static_cast<u32>(data);
        run.user_data[1] = static_cast<u32>(data >> 32);
        const Code code = {SLoadDword(4, 0, 2), SopcLiteral(Gcn::Sopc::kSCmpEqU32, 4), 0x11223344u,
                           Sopp(Gcn::Sopp::kSCbranchScc0, 1), kEnd, kUnknown};
        run.program = Place(code);
        Gcn::ComputeMemory memory = MemoryOfBlock();
        const Gcn::RunReport report = Gcn::RunComputeThread(run, none, none, 5, memory);
        Expect(report.status == RunStatus::Ok, "a scalar load reads the game's word");
        const auto page = memory.pages.find(data & ~0xFFFull);
        const u32 index = static_cast<u32>((data + 8) & 0xFFF) / 4;
        Expect(page != memory.pages.end() && ((page->second->read[index / 64] >> (index % 64)) & 1) != 0 &&
                   page->second->reader[index] == 6,
               "the read is recorded with its thread");
        // The game changing its page afterwards does not change what the run sees.
        std::memcpy(reinterpret_cast<void*>(data + 8), "\0\0\0\0", 4);
        const Gcn::RunReport again = Gcn::RunComputeThread(run, none, none, 5, memory);
        Expect(again.status == RunStatus::Ok, "the run keeps its own copy of the page");
        // Another thread reading the word: more than one reader.
        Expect(Gcn::RunComputeThread(run, none, none, 9, memory).status == RunStatus::Ok &&
                   page->second->reader[index] == Gcn::ComputeMemory::kManyReaders,
               "a second thread reading the word is recorded");
    }
    { // A scalar load whose offset is the literal after it (offset field 255, no immediate): the
      // literal counts words, and it is not run as an instruction (19/11/2026: read as register
      // 255, it sent the game's particle programs to the wrong curve and their smoke to 10^17).
        const u64 data = block + 0x2400;
        std::memcpy(reinterpret_cast<void*>(data + 4 * 0x108), "\x78\x56\x34\x12", 4);
        Gcn::ComputeRun run;
        run.user_data[0] = static_cast<u32>(data);
        run.user_data[1] = static_cast<u32>(data >> 32);
        const Code code = {SLoadDwordLiteral(4, 0), 0x108u, SopcLiteral(Gcn::Sopc::kSCmpEqU32, 4), 0x12345678u,
                           Sopp(Gcn::Sopp::kSCbranchScc0, 1), kEnd, kUnknown};
        run.program = Place(code);
        Gcn::ComputeMemory memory = MemoryOfBlock();
        const Gcn::RunReport report = Gcn::RunComputeThread(run, none, none, 0, memory);
        Expect(report.status == RunStatus::Ok && report.steps == 4,
               "a scalar load with a literal offset reads the word that many words in, in one step");
    }
    { // Reads outside the card's range fail; past the page budget too.
        const u64 data = block + 0x3000;
        Gcn::ComputeRun run;
        run.user_data[0] = static_cast<u32>(data);
        run.user_data[1] = static_cast<u32>(data >> 32);
        run.program = Place({SLoadDword(4, 0, 0), kEnd});
        Gcn::ComputeMemory narrow = MemoryOfBlock();
        narrow.high = data; // the page lies outside
        Expect(Gcn::RunComputeThread(run, none, none, 0, narrow).status == RunStatus::BadMemory,
               "a read outside the card's range fails");
        Gcn::ComputeMemory small = MemoryOfBlock();
        small.most_pages = 1; // the code itself is read directly, not through the run's pages
        run.user_data[2] = static_cast<u32>(data + 4096); // the next page, through s[2:3]
        run.user_data[3] = static_cast<u32>((data + 4096) >> 32);
        run.program = Place({SLoadDword(4, 0, 0), SLoadDword(5, 2, 0), kEnd});
        Expect(Gcn::RunComputeThread(run, none, none, 0, small).status == RunStatus::TooLarge,
               "a second page past the budget is too large");
    }

    // ---- Step 3: buffer stores ----
    const u64 data = block + 0x4000; // the buffer the stores below write
    { // A raw store (no stride): its words go to the overlay, the game's memory stays as it was.
        std::memset(reinterpret_cast<void*>(data), 0, 64);
        Gcn::ComputeRun run;
        Describe(run, data, 0, 64);
        const Code code = Join({{Vop1(Gcn::Vop1::kVMovB32, 1, kLiteral), 0x11111111u,
                                 Vop1(Gcn::Vop1::kVMovB32, 2, kLiteral), 0x22222222u},
                                Mubuf(Mubufs::kBufferStoreDwordx2, 1, 8), {kEnd}});
        run.program = Place(code);
        Gcn::ComputeMemory memory = MemoryOfBlock();
        Expect(RunThreads(run, memory, 1) == RunStatus::Ok && memory.written.size() == 2 &&
                   WordIs(memory, data + 8, 0x11111111u, Rounding::Exact) &&
                   WordIs(memory, data + 12, 0x22222222u, Rounding::Exact),
               "a raw dwordx2 store writes two words to the overlay");
        const Gcn::ComputeMemory::Word* word = Written(memory, data + 8);
        Expect(word != nullptr && word->writer == 0 && word->offset == 16, "the store's thread and place are kept");
        u32 game = 1;
        std::memcpy(&game, reinterpret_cast<const void*>(data + 8), 4);
        Expect(game == 0, "the game's memory is not written");
    }
    { // Outside the buffer's size (raw: bytes), nothing is written.
        Gcn::ComputeRun run;
        Describe(run, data, 0, 64);
        run.program = Place(Join({Mubuf(Mubufs::kBufferStoreDword, 0, 64), {kEnd}}));
        Gcn::ComputeMemory memory = MemoryOfBlock();
        Expect(RunThreads(run, memory, 1) == RunStatus::Ok && memory.written.empty(),
               "a raw store past the buffer's size writes nothing");
    }
    { // With a stride the index is checked against the element count: threads 0 and 1 write
      // their element, threads 2 and 3 are past the end.
        Gcn::ComputeRun run;
        Describe(run, data, 16, 2);
        run.program = Place(Join({Mubuf(Mubufs::kBufferStoreDword, 0, 4, 0, true), {kEnd}}));
        Gcn::ComputeMemory memory = MemoryOfBlock();
        Expect(RunThreads(run, memory, 4) == RunStatus::Ok && memory.written.size() == 2 &&
                   WordIs(memory, data + 4, 0, Rounding::Exact) && WordIs(memory, data + 20, 1, Rounding::Exact),
               "a strided store writes the elements inside the count only");
    }
    { // A lane switched off by a false v_cmpx writes nothing.
        Gcn::ComputeRun run;
        Describe(run, data, 0, 64);
        const Code code = Join({{Vop2(Gcn::Vop2::kVLshlrevB32, 2, Int(2), 0), // v2 = thread * 4
                                 Vop1(Gcn::Vop1::kVMovB32, 1, Int(7)), Vopc(kCmpxEqU32, kZero, 0)},
                                Mubuf(Mubufs::kBufferStoreDword, 1, 0, 2, false, true), {kEnd}});
        run.program = Place(code);
        Gcn::ComputeMemory memory = MemoryOfBlock();
        Expect(RunThreads(run, memory, 2) == RunStatus::Ok && memory.written.size() == 1 &&
                   WordIs(memory, data, 7, Rounding::Exact),
               "a store with its lane off after v_cmpx writes nothing");
    }
    { // A dwordx3 across the end of a page: two words in one page, one in the next.
        const u64 edge = block + 0x5000 - 8;
        Gcn::ComputeRun run;
        Describe(run, edge, 0, 64);
        const Code code = Join({{Vop1(Gcn::Vop1::kVMovB32, 1, Int(1)), Vop1(Gcn::Vop1::kVMovB32, 2, Int(2)),
                                 Vop1(Gcn::Vop1::kVMovB32, 3, Int(3))},
                                Mubuf(Mubufs::kBufferStoreDwordx3, 1, 0), {kEnd}});
        run.program = Place(code);
        Gcn::ComputeMemory memory = MemoryOfBlock();
        Expect(RunThreads(run, memory, 1) == RunStatus::Ok && memory.written.size() == 3 &&
                   WordIs(memory, edge, 1, Rounding::Exact) && WordIs(memory, edge + 4, 2, Rounding::Exact) &&
                   WordIs(memory, edge + 8, 3, Rounding::Exact),
               "a dwordx3 store across two pages writes its three words");
    }
    { // Stores outside the card's range fail; past the overlay's budget too.
        Gcn::ComputeRun run;
        Describe(run, data, 0, 64);
        run.program = Place(Join({Mubuf(Mubufs::kBufferStoreDwordx3, 0, 0), {kEnd}}));
        Gcn::ComputeMemory narrow = MemoryOfBlock();
        narrow.high = data + 8; // the third word lies outside
        Expect(RunThreads(run, narrow, 1) == RunStatus::BadMemory, "a store outside the card's range fails");
        Gcn::ComputeMemory small = MemoryOfBlock();
        small.most_written = 2;
        Expect(RunThreads(run, small, 1) == RunStatus::TooLarge, "a third word past the overlay's budget is too large");
    }

    // ---- Step 3: rounding ----
    { // What each value owes to float rounding: a float sum is Float; integer math on exact values
      // stays Exact; an integer made from a float is Rounded; a move keeps what it moves; a load is
      // Exact unless its address is not; a store's address counts too.
        std::memset(reinterpret_cast<void*>(data), 0, 64);
        Gcn::ComputeRun run;
        Describe(run, data, 0, 64);
        const Code code = Join({{Vop2(Gcn::Vop2::kVAddF32, 1, kOneFloat, 0),   // v1 = 1.0 + v0: Float
                                 Vop2(Gcn::Vop2::kVAddI32, 2, Int(1), 0),      // v2 = 1 + v0: Exact
                                 Vop1(Gcn::Vop1::kVCvtU32F32, 3, V(1)),        // v3 = u32(v1) = 1: Rounded
                                 Vop1(Gcn::Vop1::kVMovB32, 4, V(1))},          // v4 = v1: Float
                                Mubuf(Mubufs::kBufferLoadDword, 5, 32),        // v5 = a word read: Exact
                                Mubuf(Mubufs::kBufferLoadDword, 6, 32, 3, false, true), // at a Rounded place
                                Mubuf(Mubufs::kBufferStoreDword, 1, 0), Mubuf(Mubufs::kBufferStoreDword, 2, 4),
                                Mubuf(Mubufs::kBufferStoreDword, 3, 8), Mubuf(Mubufs::kBufferStoreDword, 4, 12),
                                Mubuf(Mubufs::kBufferStoreDword, 5, 16), Mubuf(Mubufs::kBufferStoreDword, 6, 20),
                                Mubuf(Mubufs::kBufferStoreDword, 2, 24, 3, false, true), // Exact value, Rounded place
                                {kEnd}});
        run.program = Place(code);
        Gcn::ComputeMemory memory = MemoryOfBlock();
        const u32 one = 0x3F800000u;
        Expect(RunThreads(run, memory, 1) == RunStatus::Ok, "the rounding program runs");
        Expect(WordIs(memory, data + 0, one, Rounding::Float), "a float result is Float");
        Expect(WordIs(memory, data + 4, 1, Rounding::Exact), "integer math on exact values is Exact");
        Expect(WordIs(memory, data + 8, 1, Rounding::Rounded), "an integer made from a float result is Rounded");
        Expect(WordIs(memory, data + 12, one, Rounding::Float), "a move keeps the rounding of what it moves");
        Expect(WordIs(memory, data + 16, 0, Rounding::Exact), "a loaded word is Exact");
        Expect(WordIs(memory, data + 20, 0, Rounding::Rounded), "a word loaded from a Rounded place is Rounded");
        Expect(WordIs(memory, data + 24, 1, Rounding::Rounded), "a store to a Rounded place is Rounded");
    }
    { // A store under a lane mask decided by a float compare: whether it happens may depend on
      // rounding, so even an exact value is Rounded.
        Gcn::ComputeRun run;
        Describe(run, data, 0, 64);
        const Code code = Join({{Vop2(Gcn::Vop2::kVAddF32, 1, kOneFloat, 0),     // v1 = 1.0: Float
                                 Vopc(0x12, kOneFloat, 1)},                       // v_cmpx_eq_f32 1.0, v1
                                Mubuf(Mubufs::kBufferStoreDword, 0, 0), {kAllOn},
                                Mubuf(Mubufs::kBufferStoreDword, 0, 4), {kEnd}});
        run.program = Place(code);
        Gcn::ComputeMemory memory = MemoryOfBlock();
        Expect(RunThreads(run, memory, 1) == RunStatus::Ok && WordIs(memory, data, 0, Rounding::Rounded),
               "a store under a mask from a float compare is Rounded");
        Expect(WordIs(memory, data + 4, 0, Rounding::Exact), "with the lane set on again by a constant, Exact");
    }

    // ---- Step 3: threads that talk through memory ----
    { // Thread 0 writes a word, then both threads read it: thread 1 reads what thread 0 wrote.
        Gcn::ComputeRun run;
        Describe(run, data, 0, 64);
        const Code code = Join({{Vop1(Gcn::Vop1::kVMovB32, 1, Int(7)), Vopc(kCmpxEqU32, kZero, 0)},
                                Mubuf(Mubufs::kBufferStoreDword, 1, 0), {kAllOn},
                                Mubuf(Mubufs::kBufferLoadDword, 2, 0), {kEnd}});
        run.program = Place(code);
        Gcn::ComputeMemory memory = MemoryOfBlock();
        Expect(RunThreads(run, memory, 2) == RunStatus::Ok && memory.cross_thread == 1 &&
                   memory.cross_address == data,
               "a thread reading another thread's write is counted");
    }
    { // Thread 0 reads a word, thread 1 writes it.
        Gcn::ComputeRun run;
        Describe(run, data, 0, 64);
        const Code code = Join({{Vopc(kCmpxEqU32, kZero, 0)}, Mubuf(Mubufs::kBufferLoadDword, 2, 0),
                                {kAllOn, Vopc(kCmpxEqU32, Int(1), 0)}, Mubuf(Mubufs::kBufferStoreDword, 0, 0),
                                {kEnd}});
        run.program = Place(code);
        Gcn::ComputeMemory memory = MemoryOfBlock();
        Expect(RunThreads(run, memory, 2) == RunStatus::Ok && memory.cross_thread == 1,
               "a thread writing what another read is counted");
    }
    { // Two threads writing the same word: counted when the values differ.
        Gcn::ComputeRun run;
        Describe(run, data, 0, 64);
        run.program = Place(Join({Mubuf(Mubufs::kBufferStoreDword, 0, 0), {kEnd}})); // the thread's number
        Gcn::ComputeMemory memory = MemoryOfBlock();
        Expect(RunThreads(run, memory, 2) == RunStatus::Ok && memory.cross_thread == 1,
               "two threads writing different values to a word are counted");
        run.program = Place(Join({{Vop1(Gcn::Vop1::kVMovB32, 1, Int(7))}, Mubuf(Mubufs::kBufferStoreDword, 1, 0),
                                  {kEnd}}));
        Gcn::ComputeMemory same = MemoryOfBlock();
        Expect(RunThreads(run, same, 2) == RunStatus::Ok && same.cross_thread == 0,
               "two threads writing the same value are not");
        run.program = Place(Join({{Vop1(Gcn::Vop1::kVMovB32, 1, Int(7))}, Mubuf(Mubufs::kBufferLoadDword, 2, 0),
                                  Mubuf(Mubufs::kBufferStoreDword, 1, 0), Mubuf(Mubufs::kBufferLoadDword, 3, 0),
                                  {kEnd}}));
        Gcn::ComputeMemory alone = MemoryOfBlock();
        Expect(RunThreads(run, alone, 1) == RunStatus::Ok && alone.cross_thread == 0,
               "a thread reading and writing its own words is not");
    }
    { // A lane that is off reads nothing: thread 1 skips the load, so its later write is not a
      // conflict with a read of its own.
        Gcn::ComputeRun run;
        Describe(run, data, 0, 64);
        const Code code = Join({{Vopc(kCmpxEqU32, kZero, 0)}, Mubuf(Mubufs::kBufferLoadDword, 2, 0x20),
                                {kEnd}});
        run.program = Place(code);
        Gcn::ComputeMemory memory = MemoryOfBlock();
        const auto page = [&] { return memory.pages.find((data + 0x20) & ~0xFFFull); };
        Expect(RunThreads(run, memory, 2) == RunStatus::Ok && page() != memory.pages.end() &&
                   page()->second->reader[((data + 0x20) & 0xFFF) / 4] == 1,
               "a lane that is off does not read");
    }
    // ---- Growth: wave instructions with one lane ----
    { // v_readfirstlane_b32: the lane's own value, into a scalar register.
        Gcn::ComputeRun run;
        const Code code = {Vop1(Gcn::Vop1::kVMovB32, 1, kLiteral), 0x1234u,
                           Vop1(Gcn::Vop1::kVReadfirstlaneB32, 20, V(1)), // s20 = v1
                           SopcLiteral(Gcn::Sopc::kSCmpEqU32, 20), 0x1234u, Sopp(Gcn::Sopp::kSCbranchScc0, 1), kEnd,
                           kUnknown};
        run.program = Place(code);
        Gcn::ComputeMemory memory = MemoryOfBlock();
        Expect(Gcn::RunComputeThread(run, none, none, 0, memory).status == RunStatus::Ok,
               "v_readfirstlane_b32 gives the lane's own value");
    }
    { // v_mbcnt_lo/hi with the constant mask -1: the thread's lane (its flat index in the group,
      // modulo 64); with a mask in a register: b.
        Gcn::ComputeRun run;
        run.threads[0] = 64;
        Describe(run, data, 0, 1024);
        run.user_data[8] = 0xFFFFFFFFu; // s8: a lane mask in a register
        const Code code = Join({{Vop1(Gcn::Vop1::kVMovB32, 4, Int(0)),
                                 Vop2(Gcn::Vop2::kVMbcntLoU32B32, 2, kMinusOne, 4), // v2 = lanes below, 0..31
                                 Vop2(Gcn::Vop2::kVMbcntHiU32B32, 3, kMinusOne, 2), // v3 = v2 + lanes below, 32..63
                                 Vop2(Gcn::Vop2::kVMbcntLoU32B32, 6, 8, 4),         // a register mask: v6 = v4
                                 Vop2(Gcn::Vop2::kVLshlrevB32, 5, Int(2), 0)},      // v5 = thread * 4
                                Mubuf(Mubufs::kBufferStoreDword, 3, 0, 5, false, true),
                                Mubuf(Mubufs::kBufferStoreDword, 6, 256, 5, false, true), {kEnd}});
        run.program = Place(code);
        Gcn::ComputeMemory memory = MemoryOfBlock();
        const u32 lane5[3] = {5, 0, 0}, lane40[3] = {40, 0, 0};
        const bool ran = Gcn::RunComputeThread(run, none, lane5, 5, memory).status == RunStatus::Ok &&
                         Gcn::RunComputeThread(run, none, lane40, 40, memory).status == RunStatus::Ok;
        Expect(ran && WordIs(memory, data + 20, 5, Rounding::Exact) && WordIs(memory, data + 160, 40, Rounding::Exact),
               "v_mbcnt with the mask -1 counts the lanes below the thread's");
        Expect(ran && WordIs(memory, data + 256 + 20, 0, Rounding::Exact) &&
                   WordIs(memory, data + 256 + 160, 0, Rounding::Exact),
               "v_mbcnt with a mask in a register gives b");
    }
    // ---- Growth: buffer atomics ----
    const auto set_word = [&](u64 address, u32 value) { std::memcpy(reinterpret_cast<void*>(address), &value, 4); };
    { // Appending: each thread takes the next place from a counter (atomic add with glc) and writes
      // there. The counter's final value does not depend on the threads' order; the places do.
        std::memset(reinterpret_cast<void*>(data), 0, 256);
        set_word(data, 10); // the counter starts at 10
        Gcn::ComputeRun run;
        Describe(run, data, 0, 1024);
        const Code code = Join({{Vop1(Gcn::Vop1::kVMovB32, 1, Int(1))},
                                MubufAtomic(Gcn::Mubuf::kBufferAtomicAdd, 1, 0, true), // v1 = old counter
                                {Vop2(Gcn::Vop2::kVLshlrevB32, 2, Int(2), 1)},          // v2 = v1 * 4
                                Mubuf(Mubufs::kBufferStoreDword, 0, 64, 2, false, true), {kEnd}});
        run.program = Place(code);
        Gcn::ComputeMemory memory = MemoryOfBlock();
        const Gcn::ComputeMemory::Word* counter = nullptr;
        const bool ran = RunThreads(run, memory, 4) == RunStatus::Ok;
        counter = Written(memory, data);
        Expect(ran && counter != nullptr && counter->value == 14 && counter->atomic == Gcn::Mubuf::kBufferAtomicAdd &&
                   counter->rounding == Rounding::Exact && counter->writer == Gcn::ComputeMemory::kManyWriters,
               "an atomic add counts every thread, and its final value is Exact");
        Expect(WordIs(memory, data + 64 + 40, 0, Rounding::Ordered) && WordIs(memory, data + 64 + 52, 3, Rounding::Ordered),
               "a store at the place an atomic handed back is Ordered");
        Expect(memory.cross_thread == 0, "atomics of several threads on a word are no conflict");
        const auto page = memory.pages.find(data & ~0xFFFull);
        const u32 index = static_cast<u32>(data & 0xFFF) / 4;
        Expect(page != memory.pages.end() && ((page->second->read[index / 64] >> (index % 64)) & 1) != 0,
               "the counter's first value is read as an input");
    }
    { // Minimum and maximum of the threads' values (5, 12, 3, 10).
        set_word(data, 0xFFFFFFFFu);
        set_word(data + 4, 0);
        Gcn::ComputeRun run;
        Describe(run, data, 0, 1024);
        const Code code = Join({{Vop2(Gcn::Vop2::kVMulI32I24, 1, Int(7), 0), Vop2(Gcn::Vop2::kVAddI32, 1, Int(5), 1),
                                 Vop2(Gcn::Vop2::kVAndB32, 1, Int(15), 1)},
                                MubufAtomic(Gcn::Mubuf::kBufferAtomicUmin, 1, 0, false),
                                MubufAtomic(Gcn::Mubuf::kBufferAtomicUmax, 1, 4, false), {kEnd}});
        run.program = Place(code);
        Gcn::ComputeMemory memory = MemoryOfBlock();
        Expect(RunThreads(run, memory, 4) == RunStatus::Ok && WordIs(memory, data, 3, Rounding::Exact) &&
                   WordIs(memory, data + 4, 12, Rounding::Exact),
               "atomic umin and umax keep the smallest and the largest value");
    }
    { // A float operand makes the word Float; a swap's word depends on the order.
        Gcn::ComputeRun run;
        Describe(run, data, 0, 1024);
        const Code code = Join({{Vop2(Gcn::Vop2::kVAddF32, 1, kOneFloat, 0)},
                                MubufAtomic(Gcn::Mubuf::kBufferAtomicUmax, 1, 8, false),
                                MubufAtomic(Gcn::Mubuf::kBufferAtomicSwap, 0, 12, false), {kEnd}});
        run.program = Place(code);
        Gcn::ComputeMemory memory = MemoryOfBlock();
        const bool ran = RunThreads(run, memory, 2) == RunStatus::Ok;
        const Gcn::ComputeMemory::Word* swapped = Written(memory, data + 12);
        Expect(ran && WordIs(memory, data + 8, 0x3F800000u, Rounding::Float), "an atomic of a float result is Float");
        Expect(swapped != nullptr && swapped->rounding == Rounding::Ordered, "a swapped word is Ordered");
    }
    { // A plain read of a word another thread changed by an atomic is a conflict, and so is an
      // atomic on a word another thread stored to.
        Gcn::ComputeRun run;
        Describe(run, data, 0, 1024);
        const Code read_after = Join({{Vop1(Gcn::Vop1::kVMovB32, 1, Int(1)), Vopc(kCmpxEqU32, kZero, 0)},
                                      MubufAtomic(Gcn::Mubuf::kBufferAtomicAdd, 1, 0, false),
                                      {kAllOn, Vopc(kCmpxEqU32, Int(1), 0)}, Mubuf(Mubufs::kBufferLoadDword, 2, 0),
                                      {kEnd}});
        run.program = Place(read_after);
        Gcn::ComputeMemory memory = MemoryOfBlock();
        Expect(RunThreads(run, memory, 2) == RunStatus::Ok && memory.cross_thread == 1,
               "a plain read of another thread's atomic word is a conflict");
        const Code atomic_after = Join({{Vopc(kCmpxEqU32, kZero, 0)}, Mubuf(Mubufs::kBufferStoreDword, 0, 0),
                                        {kAllOn, Vopc(kCmpxEqU32, Int(1), 0)},
                                        MubufAtomic(Gcn::Mubuf::kBufferAtomicAdd, 0, 0, false), {kEnd}});
        run.program = Place(atomic_after);
        Gcn::ComputeMemory again = MemoryOfBlock();
        Expect(RunThreads(run, again, 2) == RunStatus::Ok && again.cross_thread == 1,
               "an atomic on another thread's stored word is a conflict");
    }
    { // A place under a limit: only the threads that came first write, so which ones do is the
      // order's choice; their stores are marked so.
        std::memset(reinterpret_cast<void*>(data), 0, 256);
        Gcn::ComputeRun run;
        Describe(run, data, 0, 1024);
        const Code code = Join({{Vop1(Gcn::Vop1::kVMovB32, 1, Int(1))},
                                MubufAtomic(Gcn::Mubuf::kBufferAtomicAdd, 1, 0, true), // v1 = old counter
                                {Vopc(0xD4, Int(2), 1),                         // v_cmpx_gt_u32: on while 2 > v1
                                 Vop2(Gcn::Vop2::kVLshlrevB32, 2, Int(2), 1)},
                                Mubuf(Mubufs::kBufferStoreDword, 0, 64, 2, false, true), {kEnd}});
        run.program = Place(code);
        Gcn::ComputeMemory memory = MemoryOfBlock();
        const bool ran = RunThreads(run, memory, 4) == RunStatus::Ok;
        const Gcn::ComputeMemory::Word* first = Written(memory, data + 64);
        Expect(ran && memory.written.size() == 3 && first != nullptr && first->decided_by_order,
               "a store under a limit on the order's places is decided by the order");
    }
    { // A buffer with room for 2: of 4 threads that take places from a counter, the last 2 fall
      // outside it, so which threads' stores land is the order's choice.
        std::memset(reinterpret_cast<void*>(data), 0, 256);
        Gcn::ComputeRun run;
        Describe(run, data, 0, 1024); // the counter, at the start
        run.user_data[8] = static_cast<u32>(data + 64); // the elements: s[8:11], 16 bytes each, 2 of them
        run.user_data[9] = static_cast<u32>(((data + 64) >> 32) & 0xFFF) | (16u << 16);
        run.user_data[10] = 2;
        run.user_data[11] = 0;
        Code store = Mubuf(Mubufs::kBufferStoreDword, 0, 0, 1, true); // element v1 of s[8:11]
        store[1] = (store[1] & ~(0x1Fu << 16)) | (2u << 16);
        const Code code = Join({{Vop1(Gcn::Vop1::kVMovB32, 1, Int(1))},
                                MubufAtomic(Gcn::Mubuf::kBufferAtomicAdd, 1, 0, true), store, {kEnd}});
        run.program = Place(code);
        Gcn::ComputeMemory memory = MemoryOfBlock();
        Expect(RunThreads(run, memory, 4) == RunStatus::Ok && memory.written.size() == 3 &&
                   memory.cut_by_order.count(12) == 1, // the store: after v_mov (4 bytes) and the atomic (8)
               "a store placed by the order that falls outside its buffer marks the store as cut by the order");
    }
    { // A branch on a scalar compare of a place handed back by an atomic: everything after it
      // depends on the order, even a constant.
        std::memset(reinterpret_cast<void*>(data), 0, 256);
        Gcn::ComputeRun run;
        Describe(run, data, 0, 1024);
        const Code code = Join({{Vop1(Gcn::Vop1::kVMovB32, 1, Int(1))},
                                MubufAtomic(Gcn::Mubuf::kBufferAtomicAdd, 1, 0, true),
                                {Vop1(Gcn::Vop1::kVReadfirstlaneB32, 20, V(1)),    // s20 = the place
                                 SopcInline(Gcn::Sopc::kSCmpEqU32, 20, 0), Sopp(Gcn::Sopp::kSCbranchScc0, 0),
                                 Vop1(Gcn::Vop1::kVMovB32, 2, Int(5))},
                                Mubuf(Mubufs::kBufferStoreDword, 2, 64), {kEnd}});
        run.program = Place(code);
        Gcn::ComputeMemory memory = MemoryOfBlock();
        const bool ran = RunThreads(run, memory, 1) == RunStatus::Ok;
        const Gcn::ComputeMemory::Word* word = Written(memory, data + 64);
        Expect(ran && word != nullptr && word->value_rounding == Rounding::Ordered && word->decided_by_order,
               "after a branch on the order's value, even a constant depends on the order");
    }
    { // The copy s_and_saveexec keeps of EXEC keeps EXEC's own rounding: after a block on a float
      // compare, EXEC set back from the copy is exact again.
        Gcn::ComputeRun run;
        Describe(run, data, 0, 1024);
        const Code code = Join({{Vop2(Gcn::Vop2::kVAddF32, 1, kOneFloat, 0),          // v1 = 1.0: Float
                                 Vopc(0x02, kOneFloat, 1),                            // v_cmp_eq_f32: VCC Rounded
                                 Sop1(Gcn::Sop1::kSAndSaveexecB64, 20, 106),          // s[20:21] = EXEC
                                 Sop1(Gcn::Sop1::kSMovB64, kExecReg, 20)},            // EXEC = s[20:21]
                                Mubuf(Mubufs::kBufferStoreDword, 0, 0), {kEnd}});
        run.program = Place(code);
        Gcn::ComputeMemory memory = MemoryOfBlock();
        Expect(RunThreads(run, memory, 1) == RunStatus::Ok && WordIs(memory, data, 0, Rounding::Exact),
               "EXEC set back from s_and_saveexec's copy has its old rounding");
    }
    { // Outside the buffer an atomic changes nothing, and with glc gives 0 back.
        Gcn::ComputeRun run;
        Describe(run, data, 0, 64);
        const Code code = Join({{Vop1(Gcn::Vop1::kVMovB32, 1, Int(9))},
                                MubufAtomic(Gcn::Mubuf::kBufferAtomicAdd, 1, 64, true),
                                Mubuf(Mubufs::kBufferStoreDword, 1, 0), {kEnd}});
        run.program = Place(code);
        Gcn::ComputeMemory memory = MemoryOfBlock();
        Expect(RunThreads(run, memory, 1) == RunStatus::Ok && memory.written.size() == 1 &&
                   WordIs(memory, data, 0, Rounding::Exact),
               "an atomic outside the buffer changes nothing and gives 0 back");
    }
    // ---- Growth: v_cmp_class_f32, v_mad_u64_u32, v_writelane/v_readlane ----
    { // v_cmp_class_f32: 1.0 is a positive normal number (kind 8), not a negative one (kind 3).
        Gcn::ComputeRun run;
        const Code code = {Vop1(Gcn::Vop1::kVMovB32, 1, kLiteral), 0x100u, Vopc(0x88, kOneFloat, 1), // VCC: 1
                           Sopp(Gcn::Sopp::kSCbranchVccz, 4),
                           Vop1(Gcn::Vop1::kVMovB32, 1, Int(8)), Vopc(0x88, kOneFloat, 1),           // VCC: 0
                           Sopp(Gcn::Sopp::kSCbranchVccnz, 1), kEnd, kUnknown};
        run.program = Place(code);
        Gcn::ComputeMemory memory = MemoryOfBlock();
        Expect(Gcn::RunComputeThread(run, none, none, 0, memory).status == RunStatus::Ok,
               "v_cmp_class_f32 tells a positive normal number");
    }
    { // v_mad_u64_u32: 0xFFFFFFFF * 2 + 1 = 0x1_FFFFFFFF, no carry; then 0xFFFFFFFF^2 + (2^64 - 1)
      // carries out.
        Gcn::ComputeRun run;
        Describe(run, data, 0, 1024);
        const auto mad64 = [](u32 vdst, u32 sdst, u32 a, u32 b, u32 c) {
            return Code{(0b110100u << 26) | (Gcn::Vop3::kVMadU64U32 << 17) | (sdst << 8) | vdst, a | (b << 9) | (c << 18)};
        };
        const Code code = Join({{Vop1(Gcn::Vop1::kVMovB32, 1, kMinusOne), Vop1(Gcn::Vop1::kVMovB32, 2, Int(2)),
                                 Vop1(Gcn::Vop1::kVMovB32, 4, Int(1)), Vop1(Gcn::Vop1::kVMovB32, 5, Int(0))},
                                mad64(6, 20, V(1), V(2), V(4)),                     // v[6:7], carry in s20
                                Mubuf(Mubufs::kBufferStoreDwordx2, 6, 0),
                                {SopcInline(Gcn::Sopc::kSCmpEqU32, 20, 0), Sopp(Gcn::Sopp::kSCbranchScc0, 7),
                                 Vop1(Gcn::Vop1::kVMovB32, 4, kMinusOne), Vop1(Gcn::Vop1::kVMovB32, 5, kMinusOne)},
                                mad64(6, 20, V(1), V(1), V(4)),
                                {SopcInline(Gcn::Sopc::kSCmpEqU32, 20, 1), Sopp(Gcn::Sopp::kSCbranchScc0, 1), kEnd,
                                 kUnknown}});
        run.program = Place(code);
        Gcn::ComputeMemory memory = MemoryOfBlock();
        Expect(RunThreads(run, memory, 1) == RunStatus::Ok && WordIs(memory, data, 0xFFFFFFFFu, Rounding::Exact) &&
                   WordIs(memory, data + 4, 1, Rounding::Exact),
               "v_mad_u64_u32 multiplies, adds 64 bits and sets the carry");
    }
    { // v_writelane_b32 parks a scalar register in a lane; v_readlane_b32 gets it back.
        Gcn::ComputeRun run;
        run.user_data[8] = 0xCAFE;
        const Code code = {Vop2(Gcn::Vop2::kVWritelaneB32, 3, 8, Int(5)),        // v3[lane 5] = s8
                           Vop2(Gcn::Vop2::kVReadlaneB32, 21, V(3), Int(5)),     // s21 = v3[lane 5]
                           SopcLiteral(Gcn::Sopc::kSCmpEqU32, 21), 0xCAFEu, Sopp(Gcn::Sopp::kSCbranchScc0, 1), kEnd,
                           kUnknown};
        run.program = Place(code);
        Gcn::ComputeMemory memory = MemoryOfBlock();
        Expect(Gcn::RunComputeThread(run, none, none, 0, memory).status == RunStatus::Ok,
               "v_readlane_b32 gets back what v_writelane_b32 parked");
    }
    { // ds_append on the global store: the counter at byte (M0 >> 16) = 8 (word 2) starts at 5;
      // four threads get 5..8 back (Ordered) and leave 9.
        Gcn::ComputeRun run;
        Describe(run, data, 0, 1024);
        const u32 append = (0b110110u << 26) | (Gcn::Ds::kDsAppend << 18) | (1u << 17); // gds
        const Code code = Join({{Sop1(Gcn::Sop1::kSMovB32, 124, kLiteral), 0x00080000u, // M0
                                 append, 1u << 24,                                     // v1 = old counter
                                 Vop2(Gcn::Vop2::kVLshlrevB32, 2, Int(2), 0)},         // v2 = thread * 4
                                Mubuf(Mubufs::kBufferStoreDword, 1, 0, 2, false, true), {kEnd}});
        run.program = Place(code);
        Gcn::ComputeMemory memory = MemoryOfBlock();
        memory.global_store.assign(16, 0);
        memory.global_store[2] = 5;
        const bool ran = RunThreads(run, memory, 4) == RunStatus::Ok;
        Expect(ran && memory.global_store[2] == 9 && memory.global_used.count(2) == 1 &&
                   WordIs(memory, data, 5, Rounding::Ordered) && WordIs(memory, data + 12, 8, Rounding::Ordered),
               "ds_append counts the threads in the global store and hands back the old count");
    }
    // ---- Growth: stores through the buffer's format ----
    { // buffer_store_format_xy into 8_8 UNORM (data format 3, number format 0): 1.0 and 0.5 become
      // 0xFF and 0x80 in the element's two bytes; the word's other bytes stay as they were.
        set_word(data, 0xAABBCCDDu);
        Gcn::ComputeRun run;
        Describe(run, data, 0, 1024);
        run.user_data[7] = (3u << 15) | (0u << 12); // data format 8_8, number format UNORM
        const Code code = Join({{Vop1(Gcn::Vop1::kVMovB32, 1, kOneFloat), Vop1(Gcn::Vop1::kVMovB32, 2, 240)}, // 1.0, 0.5
                                Mubuf(Mubufs::kBufferStoreFormatXy, 1, 2), {kEnd}});
        run.program = Place(code);
        Gcn::ComputeMemory memory = MemoryOfBlock();
        Expect(RunThreads(run, memory, 1) == RunStatus::Ok && WordIs(memory, data, 0x80FFCCDDu, Rounding::Exact),
               "buffer_store_format_xy converts to 8-bit UNORM and keeps the word's other bytes");
    }
    { // buffer_store_format_x into a 16-bit float (data format 2, number format 7): 1.0 is 0x3C00.
        set_word(data + 8, 0x12345678u);
        Gcn::ComputeRun run;
        Describe(run, data, 0, 1024);
        run.user_data[7] = (2u << 15) | (7u << 12);
        const Code code = Join({{Vop1(Gcn::Vop1::kVMovB32, 1, kOneFloat)}, Mubuf(Mubufs::kBufferStoreFormatX, 1, 8),
                                {kEnd}});
        run.program = Place(code);
        Gcn::ComputeMemory memory = MemoryOfBlock();
        Expect(RunThreads(run, memory, 1) == RunStatus::Ok && WordIs(memory, data + 8, 0x12343C00u, Rounding::Exact),
               "buffer_store_format_x writes a 16-bit float");
    }
    { // Two threads writing the two 16-bit halves of one word (format 16, element = thread): no
      // conflict, the word holds both.
        set_word(data + 16, 0);
        Gcn::ComputeRun run;
        Describe(run, data + 16, 2, 8); // stride 2: element n at byte 2n
        run.user_data[7] = (2u << 15) | (4u << 12); // data format 16, number format UINT
        const Code code = Join({{Vop2(Gcn::Vop2::kVAddI32, 1, Int(7), 0)},              // v1 = thread + 7
                                Mubuf(Mubufs::kBufferStoreFormatX, 1, 0, 0, true), {kEnd}}); // element v0
        run.program = Place(code);
        Gcn::ComputeMemory memory = MemoryOfBlock();
        Expect(RunThreads(run, memory, 2) == RunStatus::Ok && memory.cross_thread == 0 &&
                   WordIs(memory, data + 16, 0x00080007u, Rounding::Exact),
               "two threads writing the two halves of a word are no conflict");
    }
    { // A formatted store (32-bit UINT) at a place an atomic handed out: the word is Ordered, but its
      // value keeps its own rounding (Exact), so the check compares it as a set; it is word 0 of
      // its store.
        std::memset(reinterpret_cast<void*>(data), 0, 256);
        Gcn::ComputeRun run;
        Describe(run, data, 0, 1024); // the counter
        run.user_data[8] = static_cast<u32>(data + 64);
        run.user_data[9] = static_cast<u32>(((data + 64) >> 32) & 0xFFF) | (4u << 16); // stride 4
        run.user_data[10] = 16;
        run.user_data[11] = (4u << 15) | (4u << 12); // data format 32, number format UINT
        Code store = Mubuf(Mubufs::kBufferStoreFormatX, 0, 0, 1, true); // element v1 of s[8:11]
        store[1] = (store[1] & ~(0x1Fu << 16)) | (2u << 16);
        const Code code = Join({{Vop1(Gcn::Vop1::kVMovB32, 1, Int(1))},
                                MubufAtomic(Gcn::Mubuf::kBufferAtomicAdd, 1, 0, true), store, {kEnd}});
        run.program = Place(code);
        Gcn::ComputeMemory memory = MemoryOfBlock();
        const bool ran = RunThreads(run, memory, 2) == RunStatus::Ok;
        const Gcn::ComputeMemory::Word* word = Written(memory, data + 68);
        Expect(ran && word != nullptr && word->value == 1 && word->rounding == Rounding::Ordered &&
                   word->value_rounding == Rounding::Exact && word->part == 0,
               "a formatted store at an order-given place keeps its value's own rounding");
    }
    { // An if on a float compare (s_and_saveexec, s_cbranch_execz): after EXEC is set back, an exact
      // value stored is Exact again (the branch on EXEC decides nothing the mask does not carry).
        Gcn::ComputeRun run;
        Describe(run, data, 0, 1024);
        const Code code = Join({{Vop2(Gcn::Vop2::kVAddF32, 1, kOneFloat, 0),        // v1 = 1.0: Float
                                 Vopc(0x02, kOneFloat, 1),                          // VCC: Rounded
                                 Sop1(Gcn::Sop1::kSAndSaveexecB64, 20, 106),        // if
                                 Sopp(Gcn::Sopp::kSCbranchExecz, 0),                // skip the (empty) block
                                 Sop1(Gcn::Sop1::kSMovB64, kExecReg, 20)},          // end if
                                Mubuf(Mubufs::kBufferStoreDword, 0, 0), {kEnd}});
        run.program = Place(code);
        Gcn::ComputeMemory memory = MemoryOfBlock();
        Expect(RunThreads(run, memory, 1) == RunStatus::Ok && WordIs(memory, data, 0, Rounding::Exact),
               "a branch on EXEC does not make later values depend on rounding");
    }
    // ---- Growth: the group's shared memory ----
    const auto ds = [](u32 op, u32 offset, u32 addr, u32 data0, u32 dst) {
        return Code{(0b110110u << 26) | (op << 18) | (offset & 0xFFFF), addr | (data0 << 8) | (dst << 24)};
    };
    { // Each thread keeps a value in its own place of the shared memory and reads it back.
        Gcn::ComputeRun run;
        Describe(run, data, 0, 1024);
        const Code code = Join({{Vop2(Gcn::Vop2::kVLshlrevB32, 2, Int(2), 0), // v2 = thread * 4
                                 Vop2(Gcn::Vop2::kVAddI32, 1, Int(50), 0)},   // v1 = thread + 50
                                ds(Gcn::Ds::kDsWriteB32, 0, 2, 1, 0), ds(Gcn::Ds::kDsReadB32, 0, 2, 0, 3),
                                Mubuf(Mubufs::kBufferStoreDword, 3, 0, 2, false, true), {kEnd}});
        run.program = Place(code);
        Gcn::ComputeMemory memory = MemoryOfBlock();
        Expect(RunThreads(run, memory, 2) == RunStatus::Ok && memory.cross_thread == 0 &&
                   WordIs(memory, data, 50, Rounding::Exact) && WordIs(memory, data + 4, 51, Rounding::Exact),
               "each thread reads back its own place of the shared memory");
    }
    { // ds_write2_b64 and ds_read2_b64: two 64-bit values at once, the offsets counted in 8 bytes
      // (here 0 and 2: bytes 0 and 16 after each thread's 32-byte place).
        Gcn::ComputeRun run;
        Describe(run, data, 0, 1024);
        const u32 write2 = (0b110110u << 26) | (Gcn::Ds::kDsWrite2B64 << 18) | (2u << 8);
        const u32 read2 = (0b110110u << 26) | (Gcn::Ds::kDsRead2B64 << 18) | (2u << 8);
        const Code code = Join({{Vop2(Gcn::Vop2::kVLshlrevB32, 2, Int(5), 0),       // v2 = thread * 32
                                 Vop2(Gcn::Vop2::kVAddI32, 4, Int(10), 0),          // v4..v7 = thread + 10, 20, 30, 40
                                 Vop2(Gcn::Vop2::kVAddI32, 5, Int(20), 0),
                                 Vop2(Gcn::Vop2::kVAddI32, 6, Int(30), 0),
                                 Vop2(Gcn::Vop2::kVAddI32, 7, Int(40), 0),
                                 write2, 2u | (4u << 8) | (6u << 16),               // v[4:5] at +0, v[6:7] at +16
                                 read2, 2u | (8u << 24),                             // v8..v11 back
                                 Vop2(Gcn::Vop2::kVLshlrevB32, 12, Int(4), 0)},     // v12 = thread * 16
                                Mubuf(Mubufs::kBufferStoreDword, 8, 0, 12, false, true),
                                Mubuf(Mubufs::kBufferStoreDword, 9, 4, 12, false, true),
                                Mubuf(Mubufs::kBufferStoreDword, 10, 8, 12, false, true),
                                Mubuf(Mubufs::kBufferStoreDword, 11, 12, 12, false, true), {kEnd}});
        run.program = Place(code);
        Gcn::ComputeMemory memory = MemoryOfBlock();
        Expect(RunThreads(run, memory, 2) == RunStatus::Ok && WordIs(memory, data, 10, Rounding::Exact) &&
                   WordIs(memory, data + 4, 20, Rounding::Exact) && WordIs(memory, data + 8, 30, Rounding::Exact) &&
                   WordIs(memory, data + 12, 40, Rounding::Exact) && WordIs(memory, data + 28, 41, Rounding::Exact),
               "ds_write2_b64 and ds_read2_b64 move two 64-bit values, offsets in 8 bytes");
    }
    { // The exact division's three steps (numbers in the usual range): v_div_scale_f32 passes its
      // first operand through and clears the flag in VCC; v_div_fmas_f32 is a fused multiply-add;
      // v_div_fixup_f32 gives numerator / denominator. 3 / 4 = 0.75.
        Gcn::ComputeRun run;
        Describe(run, data, 0, 1024);
        const auto vop3 = [](u32 op, u32 dst_bits, u32 a, u32 b, u32 c) {
            return Code{(0b110100u << 26) | (op << 17) | dst_bits, a | (b << 9) | (c << 18)};
        };
        const Code code = Join({{Vop1(Gcn::Vop1::kVMovB32, 1, kLiteral), 0x40400000u, // v1 = 3.0
                                 Vop1(Gcn::Vop1::kVMovB32, 2, 246)},                // v2 = 4.0
                                vop3(Gcn::Vop3::kVDivScaleF32, (106u << 8) | 3, V(2), V(2), V(1)), // v3, vcc
                                vop3(Gcn::Vop3::kVDivFmasF32, 4, V(1), V(2), V(3)),                // v4 = 3*4 + 4
                                vop3(Gcn::Vop3::kVDivFixupF32, 5, V(4), V(2), V(1)),               // v5 = 3 / 4
                                Mubuf(Mubufs::kBufferStoreDword, 3, 0), Mubuf(Mubufs::kBufferStoreDword, 4, 4),
                                Mubuf(Mubufs::kBufferStoreDword, 5, 8), {kEnd}});
        run.program = Place(code);
        Gcn::ComputeMemory memory = MemoryOfBlock();
        const Gcn::RunReport report = Gcn::RunComputeThread(run, none, none, 0, memory);
        const Gcn::ComputeMemory::Word* scaled = Written(memory, data);
        const Gcn::ComputeMemory::Word* fmas = Written(memory, data + 4);
        const Gcn::ComputeMemory::Word* fixed = Written(memory, data + 8);
        Expect(report.status == RunStatus::Ok && scaled != nullptr && scaled->value == 0x40800000u && fmas != nullptr &&
                   fmas->value == 0x41800000u && fixed != nullptr && fixed->value == 0x3F400000u,
               "v_div_scale_f32, v_div_fmas_f32 and v_div_fixup_f32 give 4, 16 and 3 / 4");
    }
    { // Thread 1 reads the word thread 0 wrote: threads talking through the shared memory.
        Gcn::ComputeRun run;
        const Code code = Join({{Vop1(Gcn::Vop1::kVMovB32, 2, Int(0)), Vopc(kCmpxEqU32, kZero, 0)},
                                ds(Gcn::Ds::kDsWriteB32, 0, 2, 0, 0), {kAllOn}, ds(Gcn::Ds::kDsReadB32, 0, 2, 0, 3),
                                {kEnd}});
        run.program = Place(code);
        Gcn::ComputeMemory memory = MemoryOfBlock();
        Expect(RunThreads(run, memory, 2) == RunStatus::Ok && memory.cross_thread == 1,
               "a thread reading another's word of the shared memory is counted");
    }

    // ---- Operand 249: the SDWA word after a VOP1, VOP2 or VOPC instruction ----
    { // Word: [7:0] src0, [10:8] dst_sel (VOPC: [14:8] sdst, [15] sd), [12:11] dst_unused,
      // [15:14] omod, [18:16] src0_sel, [19] sext, [20] neg, [21] abs, [23] s0, [26:24] src1_sel,
      // [31] s1. Selects: 0..3 bytes, 4 low half, 5 high half, 6 the whole word.
        constexpr u32 kSdwa = 249, kVcc = 106, kWhole = 6u << 8;
        const u64 out = block + 0x7000;
        Gcn::ComputeRun run;
        Describe(run, out, 0, 64);
        const Code code = Join({{Vop1(Gcn::Vop1::kVMovB32, 1, kLiteral), 0x8081FF7Fu,
                                 Vop1(Gcn::Vop1::kVMovB32, 6, kLiteral), 0x00008081u,
                                 Vop1(Gcn::Vop1::kVMovB32, 10, kLiteral), 0x000000F0u,
                                 Vop1(Gcn::Vop1::kVMovB32, 12, kLiteral), 0xC0000000u, // -2.0
                                 Vop1(Gcn::Vop1::kVMovB32, 13, kOneFloat),
                                 Vop1(Gcn::Vop1::kVMovB32, 24, kLiteral), 0x11223344u,
                                 Sop1(Gcn::Sop1::kSMovB64, kVcc, kMinusOne),
                                 // v20: byte 1 of v1 (0xFF), sign-extended
                                 Vop1(Gcn::Vop1::kVMovB32, 20, kSdwa), 1u | kWhole | (1u << 16) | (1u << 19),
                                 // v21: the high half of v1, zero-extended
                                 Vop1(Gcn::Vop1::kVMovB32, 21, kSdwa), 1u | kWhole | (5u << 16),
                                 // v22: v_cndmask_b32 v22, 0, 1 with VCC on, as the game's 0x86860680
                                 Vop2(Gcn::Vop2::kVCndmaskB32, 22, kSdwa, Int(1)), 0x86860680u,
                                 // s[10:11]: v21 == v6 (v_cmp_eq_u32, result to the pair the word names)
                                 Vopc(0xC2, kSdwa, 6), 21u | (1u << 15) | (10u << 8) | (6u << 16) | (6u << 24),
                                 Vop1(Gcn::Vop1::kVMovB32, 23, 10),
                                 // v24: v1's low byte into byte 2 of v24, the rest kept
                                 Vop1(Gcn::Vop1::kVMovB32, 24, kSdwa), 1u | (2u << 8) | (2u << 11) | (6u << 16),
                                 // v25: v10's low byte into byte 1, its sign above it, zero below
                                 Vop1(Gcn::Vop1::kVMovB32, 25, kSdwa), 10u | (1u << 8) | (1u << 11) | (6u << 16),
                                 // v26: (|v12| + v13) * 2 (abs on src0, OMOD 1)
                                 Vop2(Gcn::Vop2::kVAddF32, 26, kSdwa, 13),
                                 12u | kWhole | (1u << 14) | (6u << 16) | (1u << 21) | (6u << 24)},
                                Mubuf(Mubufs::kBufferStoreDwordx4, 20, 0), Mubuf(Mubufs::kBufferStoreDwordx3, 24, 16),
                                {kEnd}});
        run.program = Place(code);
        Gcn::ComputeMemory memory = MemoryOfBlock();
        const RunStatus status = RunThreads(run, memory, 1);
        const auto value = [&](u32 at) {
            const Gcn::ComputeMemory::Word* word = Written(memory, out + at);
            return word != nullptr ? word->value : 0xDEADBEEFu;
        };
        Expect(status == RunStatus::Ok, "instructions with an SDWA word run, each taking its two words");
        Expect(value(0) == 0xFFFFFFFFu, "SDWA: a byte of the source, sign-extended");
        Expect(value(4) == 0x8081u, "SDWA: the high half of the source, zero-extended");
        Expect(value(8) == 1u, "SDWA: v_cndmask_b32 with constants 0 and 1 (S0, S1) as the game writes it");
        Expect(value(12) == 1u, "SDWA: a compare writes the scalar pair its word names");
        Expect(value(16) == 0x117F3344u, "SDWA: a result into byte 2, the rest of the register kept");
        Expect(value(20) == 0xFFFFF000u, "SDWA: a result into byte 1, its sign above, zero below");
        Expect(value(24) == 0x40C00000u, "SDWA: |x| on a source and the doubling OMOD on a float result");
    }
    { // A vertex run without a ComputeMemory: its buffer store goes to its own overlay (a later
      // read of the run sees it), never to the game's memory; a vertex past the buffer's count
      // writes nothing. As the vertex program 63DC0A0C: load, change, store back by vertex index.
        const u64 buffer = block + 0x8000;
        u32* words = reinterpret_cast<u32*>(buffer);
        words[2] = 10;
        u32 user_data[16] = {};
        user_data[4] = static_cast<u32>(buffer);
        user_data[5] = static_cast<u32>((buffer >> 32) & 0xFFF) | (4u << 16); // stride 4
        user_data[6] = 4;                                                      // four records
        constexpr u32 kExportX = (0b111110u << 26) | (12u << 4) | 1u;
        const u64 program = Place(Join({Mubuf(Mubufs::kBufferLoadDword, 1, 0, 0, true),
                                        {Vop2(Gcn::Vop2::kVAddI32, 1, Int(5), 1)},
                                        Mubuf(Mubufs::kBufferStoreDword, 1, 0, 0, true),
                                        Mubuf(Mubufs::kBufferLoadDword, 2, 0, 0, true),
                                        {Vop1(Gcn::Vop1::kVCvtF32U32, 3, V(2)), kExportX, 3u, kEnd}}));
        float position[4] = {};
        const Gcn::RunReport inside = Gcn::RunVertexProgram(program, user_data, 2, 0, position);
        Expect(inside.status == RunStatus::Ok && position[0] == 15.0f && words[2] == 10,
               "a vertex run's store is read back by the run and does not reach the game");
        const Gcn::RunReport past = Gcn::RunVertexProgram(program, user_data, 5, 0, position);
        Expect(past.status == RunStatus::Ok && position[0] == 0.0f, "a vertex past the buffer's count stores nothing");
    }
    if (argc > 1) {
        CheckBokeh(argv[1]);
    }
    std::printf("%d failure(s)\n", g_failures);
    return g_failures == 0 ? 0 : 1;
}
