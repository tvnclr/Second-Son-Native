// SPDX-License-Identifier: GPL-3.0-or-later
// The compute side of the interpreter (gcn_interp.cpp, RunComputeThread), on hand-assembled
// programs: the registers a thread starts with, the end of a program, what a lone thread cannot
// do (a barrier), and the memory a compute run reads (its own copy of the game's pages).
// Build: .\tools\check.ps1 -Exe out\t\gcn_interp_test.exe src\tests\gcn_interp_test.cpp src\gpu\gcn_interp.cpp
#include <cstdio>
#include <cstring>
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

// Encodings (GCN, as gcn_opcodes.h numbers them).
u32 Sopp(u32 op, s16 offset = 0) { return 0xBF800000u | (op << 16) | static_cast<u16>(offset); }
u32 SopcLiteral(u32 op, u32 sreg) { return 0xBF000000u | (op << 16) | (255u << 8) | sreg; }
u32 SopcInline(u32 op, u32 sreg, u32 small) { return 0xBF000000u | (op << 16) | ((128u + small) << 8) | sreg; }
u32 SLoadDword(u32 sdst, u32 sbase_pair, u32 dword_offset) {
    return (0b11000u << 27) | (Gcn::Smrd::kSLoadDword << 22) | (sdst << 15) | ((sbase_pair / 2) << 9) | (1u << 8) |
           dword_offset;
}
constexpr u32 kUnknown = 0xC8000000u; // an interpolation instruction: never in compute programs

// Puts `code` at the start of the block and returns its address.
u64 Place(const std::vector<u32>& code) {
    std::memcpy(g_block, code.data(), code.size() * 4);
    return reinterpret_cast<u64>(g_block);
}

Gcn::ComputeMemory MemoryOfBlock() {
    Gcn::ComputeMemory memory;
    memory.low = reinterpret_cast<u64>(g_block);
    memory.high = memory.low + kBlockBytes;
    return memory;
}

} // namespace

int main() {
    g_block = static_cast<u8*>(VirtualAlloc(nullptr, kBlockBytes, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
    const u32 group[3] = {7, 8, 9}, thread[3] = {3, 4, 5};
    const u32 none[3] = {0, 0, 0};

    { // s_endpgm alone ends a compute thread well.
        Gcn::ComputeRun run;
        run.program = Place({Sopp(Gcn::Sopp::kSEndpgm)});
        Gcn::ComputeMemory memory = MemoryOfBlock();
        const Gcn::RunReport report = Gcn::RunComputeThread(run, none, none, 0, memory);
        Expect(report.status == Gcn::RunStatus::Ok && report.steps == 1, "s_endpgm ends the thread");
    }
    { // The registers a thread starts with: user data in s0.., the group's number along the axes
      // asked for (x and z here) from the first system register on.
        Gcn::ComputeRun run;
        run.user_data[0] = 0x12345678;
        run.group_number_axes = 0b101;
        run.first_system_register = 2;
        // Each check jumps to the unknown instruction at the end when it fails.
        std::vector<u32> code = {
            SopcInline(Gcn::Sopc::kSCmpEqU32, 2, 7), Sopp(Gcn::Sopp::kSCbranchScc0, 7), // s2 == group x
            SopcInline(Gcn::Sopc::kSCmpEqU32, 3, 9), Sopp(Gcn::Sopp::kSCbranchScc0, 5), // s3 == group z
            SopcLiteral(Gcn::Sopc::kSCmpEqU32, 0), 0x12345678u,                         // s0 == user data
            Sopp(Gcn::Sopp::kSCbranchScc0, 2),
            Sopp(Gcn::Sopp::kSEndpgm), Sopp(Gcn::Sopp::kSEndpgm), kUnknown};
        run.program = Place(code);
        Gcn::ComputeMemory memory = MemoryOfBlock();
        const Gcn::RunReport report = Gcn::RunComputeThread(run, group, thread, 0, memory);
        Expect(report.status == Gcn::RunStatus::Ok, "user data and the group's numbers are where the program looks");
    }
    { // A barrier: a lone thread cannot keep it, so the run says the instruction is not covered.
        Gcn::ComputeRun run;
        run.program = Place({Sopp(Gcn::Sopp::kSBarrier), Sopp(Gcn::Sopp::kSEndpgm)});
        Gcn::ComputeMemory memory = MemoryOfBlock();
        const Gcn::RunReport report = Gcn::RunComputeThread(run, none, none, 0, memory);
        Expect(report.status == Gcn::RunStatus::UnknownInstruction, "s_barrier is not run by one thread");
    }
    { // A scalar load reads the run's own copy of the page, and the copy records the read.
        const u64 data = reinterpret_cast<u64>(g_block) + 0x2000;
        std::memcpy(reinterpret_cast<void*>(data + 8), "\x44\x33\x22\x11", 4);
        Gcn::ComputeRun run;
        run.user_data[0] = static_cast<u32>(data);
        run.user_data[1] = static_cast<u32>(data >> 32);
        std::vector<u32> code = {SLoadDword(4, 0, 2), SopcLiteral(Gcn::Sopc::kSCmpEqU32, 4), 0x11223344u,
                                 Sopp(Gcn::Sopp::kSCbranchScc0, 1), Sopp(Gcn::Sopp::kSEndpgm), kUnknown};
        run.program = Place(code);
        Gcn::ComputeMemory memory = MemoryOfBlock();
        const Gcn::RunReport report = Gcn::RunComputeThread(run, none, none, 5, memory);
        Expect(report.status == Gcn::RunStatus::Ok, "a scalar load reads the game's word");
        const auto page = memory.pages.find(data & ~0xFFFull);
        const u32 index = static_cast<u32>((data + 8) & 0xFFF) / 4;
        Expect(page != memory.pages.end() && ((page->second->read[index / 64] >> (index % 64)) & 1) != 0 &&
                   page->second->first_reader[index] == 6,
               "the read is recorded with its thread");
        // The game changing its page afterwards does not change what the run sees.
        std::memcpy(reinterpret_cast<void*>(data + 8), "\0\0\0\0", 4);
        const Gcn::RunReport again = Gcn::RunComputeThread(run, none, none, 5, memory);
        Expect(again.status == Gcn::RunStatus::Ok, "the run keeps its own copy of the page");
    }
    { // Reads outside the card's range fail; past the page budget too.
        const u64 data = reinterpret_cast<u64>(g_block) + 0x3000;
        Gcn::ComputeRun run;
        run.user_data[0] = static_cast<u32>(data);
        run.user_data[1] = static_cast<u32>(data >> 32);
        run.program = Place({SLoadDword(4, 0, 0), Sopp(Gcn::Sopp::kSEndpgm)});
        Gcn::ComputeMemory narrow = MemoryOfBlock();
        narrow.high = data; // the page lies outside
        Expect(Gcn::RunComputeThread(run, none, none, 0, narrow).status == Gcn::RunStatus::BadMemory,
               "a read outside the card's range fails");
        Gcn::ComputeMemory small = MemoryOfBlock();
        small.most_pages = 1; // the code itself is read directly, not through the run's pages
        run.user_data[2] = static_cast<u32>(data + 4096); // the next page, through s[2:3]
        run.user_data[3] = static_cast<u32>((data + 4096) >> 32);
        std::vector<u32> two = {SLoadDword(4, 0, 0), SLoadDword(5, 2, 0), Sopp(Gcn::Sopp::kSEndpgm)};
        run.program = Place(two);
        Expect(Gcn::RunComputeThread(run, none, none, 0, small).status == Gcn::RunStatus::TooLarge,
               "a second page past the budget is too large");
    }
    std::printf("%d failure(s)\n", g_failures);
    return g_failures == 0 ? 0 : 1;
}
