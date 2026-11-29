// SPDX-License-Identifier: GPL-3.0-or-later
// Test program for the game's map and unmap calls (src/kernel/memory.cpp) over AddrSpace: an unmap
// gives back every mapping inside its range, also when the range has a hole (a piece unmapped
// before) or runs past the last mapping, so the memory counted against the commit limit comes back
// and the addresses can be mapped again. Not part of ssn.exe. Build and run:
//   powershell -NoProfile -File tools\check.ps1 -Exe out\memory\map_test.exe src\kernel\memory.cpp
//       src\core\addrspace.cpp src\tests\memory_test_support.cpp src\tests\memory_map_test.cpp
//   out\memory\map_test.exe          add -v to print every log line
#include <cstring>
#include <string>

#include "core/addrspace.h"
#include "kernel/memory.h"
#include "kernel/sync_internal.h"
#include "memory_test_support.h"

// The single-threaded test never waits on a lock; these only satisfy the linker.
namespace Kernel::Sync {
void Lock::LockSlow() {
    while (!try_lock()) {
    }
}
void WakeOneU32(const volatile u32*) {}
} // namespace Kernel::Sync

namespace {

constexpr u64 kPage = 16 * 1024;
constexpr s32 kRead = 0x01, kWrite = 0x02;
constexpr s32 kFixed = 0x10, kVoid = 0x100, kAnon = 0x1000;

using MmapFn = PS4_ABI void* (*)(void*, u64, s32, s32, s32, s64);
using MunmapFn = PS4_ABI s32 (*)(u64, u64);

u64 Committed() { return AddrSpace::GetStats().committed; }

} // namespace

int main(int argc, char** argv) {
    TestSupport::SetVerbose(argc > 1 && std::strcmp(argv[1], "-v") == 0);
    std::string error;
    CHECK(AddrSpace::Init(&error));
    const auto mmap = reinterpret_cast<MmapFn>(TestSupport::FindExport("libkernel", "mmap"));
    const auto munmap = reinterpret_cast<MunmapFn>(TestSupport::FindExport("libkernel", "sceKernelMunmap"));
    CHECK(mmap != nullptr && munmap != nullptr);
    if (mmap == nullptr || munmap == nullptr) {
        return TestSupport::Finish();
    }
    const auto failed = reinterpret_cast<void*>(~0ull);

    TestSupport::Section("Unmap of a range with a hole in it");
    // A reserved range of 1 MiB, with two pieces of 64 KiB mapped inside it.
    void* range = mmap(nullptr, 64 * kPage, 0, kVoid | kAnon, -1, 0);
    CHECK(range != failed);
    const u64 a = reinterpret_cast<u64>(range);
    CHECK_EQ(Committed(), 0);
    CHECK(mmap(range, 4 * kPage, kRead | kWrite, kFixed | kAnon, -1, 0) == range);
    CHECK(mmap(reinterpret_cast<void*>(a + 8 * kPage), 4 * kPage, kRead | kWrite, kFixed | kAnon, -1, 0) ==
          reinterpret_cast<void*>(a + 8 * kPage));
    CHECK_EQ(Committed(), 8 * kPage);
    std::memset(range, 0x5a, 4 * kPage); // the memory is there
    // One page of the first piece first: a hole in the range.
    CHECK_EQ(munmap(a, kPage), 0);
    CHECK_EQ(Committed(), 7 * kPage);
    // Then the whole range: everything comes back.
    CHECK_EQ(munmap(a, 64 * kPage), 0);
    CHECK_EQ(Committed(), 0);
    CHECK_EQ(AddrSpace::GetStats().reserved, 0);
    CHECK(!AddrSpace::IsReserved(a + kPage, kPage));
    // The addresses can be had again.
    CHECK(mmap(range, 64 * kPage, kRead | kWrite, kFixed | kAnon, -1, 0) == range);
    CHECK_EQ(Committed(), 64 * kPage);
    CHECK_EQ(munmap(a, 64 * kPage), 0);
    CHECK_EQ(Committed(), 0);

    TestSupport::Section("Unmap of a range that runs past the mapping");
    void* piece = mmap(nullptr, 4 * kPage, kRead | kWrite, kAnon, -1, 0);
    CHECK(piece != failed);
    CHECK_EQ(Committed(), 4 * kPage);
    CHECK_EQ(munmap(reinterpret_cast<u64>(piece), 8 * kPage), 0);
    CHECK_EQ(Committed(), 0);
    CHECK_EQ(AddrSpace::GetStats().reserved, 0);

    TestSupport::Section("Unmap of nothing mapped");
    CHECK_EQ(munmap(a, kPage), 0);
    CHECK_EQ(Committed(), 0);
    return TestSupport::Finish();
}
