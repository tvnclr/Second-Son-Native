// SPDX-License-Identifier: GPL-3.0-or-later
// Test program for AddrSpace (src/core/addrspace.cpp). Not part of ssn.exe. Build and run:
//   powershell -NoProfile -File tools\check.ps1 -Exe out\memory\addrspace_test.exe
//       src\core\addrspace.cpp src\tests\memory_test_support.cpp src\tests\memory_addrspace_test.cpp
//   out\memory\addrspace_test.exe            the normal run
//   out\memory\addrspace_test.exe occupied   checks the report of Init when an area is taken
//   add -v to print every log line
#include <cstdio>
#include <cstring>
#include <string>

#include <windows.h>

#include "core/addrspace.h"
#include "memory_test_support.h"

using namespace AddrSpace;

namespace {

// What Windows says about the page at `addr`.
MEMORY_BASIC_INFORMATION Query(u64 addr) {
    MEMORY_BASIC_INFORMATION mbi{};
    VirtualQuery(reinterpret_cast<void*>(addr), &mbi, sizeof(mbi));
    return mbi;
}
DWORD StateOf(u64 addr) {
    return Query(addr).State;
}
DWORD ProtectionOf(u64 addr) {
    return Query(addr).Protect;
}
u8* Bytes(u64 addr) {
    return reinterpret_cast<u8*>(addr);
}
bool AllZero(u64 addr, u64 size) {
    for (u64 i = 0; i < size; ++i) {
        if (Bytes(addr)[i] != 0) {
            return false;
        }
    }
    return true;
}

int RunOccupied() {
    TestSupport::Section("Init reports the area that is taken and what holds it");
    // Something sits in the middle of the runtime area before Init runs.
    const u64 squatter = kRuntimeBase + 0x1230000;
    void* got = VirtualAlloc(reinterpret_cast<void*>(squatter), 0x20000, MEM_RESERVE, PAGE_NOACCESS);
    CHECK_EQ(got, reinterpret_cast<void*>(squatter));
    const u32 errors_before = TestSupport::LogCount(Log::Level::Error);
    std::string error;
    CHECK(!Init(&error));
    std::printf("   message: %s\n", error.c_str());
    CHECK(error.find("runtime area") != std::string::npos);
    CHECK(error.find("0x901230000") != std::string::npos); // the occupant's address
    CHECK(error.find("+0x20000") != std::string::npos);    // and its size
    CHECK(error.find("reserved private memory") != std::string::npos);
    CHECK(error.find("image area") == std::string::npos);
    CHECK_EQ(TestSupport::LogCount(Log::Level::Error), errors_before + 1);
    // The area reserved before the failure was given back, and nothing works without Init.
    CHECK_EQ(StateOf(kImageBase), MEM_FREE);
    CHECK_EQ(StateOf(kArenaBase), MEM_FREE);
    CHECK_EQ(Reserve(0, kPageSize, 0, false), 0);
    CHECK_EQ(ReserveRuntime(kPageSize, 0), 0);
    CHECK(!Commit(kArenaBase, kPageSize, kRead));
    // Once the range is free, Init succeeds.
    VirtualFree(got, 0, MEM_RELEASE);
    CHECK(Init(&error));
    CHECK_EQ(StateOf(kRuntimeBase), MEM_RESERVE);
    return TestSupport::Finish();
}

int RunNormal() {
    TestSupport::Section("Init");
    std::string error;
    CHECK(Init(&error));
    CHECK(error.empty());
    CHECK(Init(nullptr)); // a second call changes nothing
    CHECK_EQ(StateOf(kImageBase), MEM_RESERVE);
    CHECK_EQ(StateOf(kImageBase + kImageSize - 0x1000), MEM_RESERVE);
    CHECK_EQ(StateOf(kRuntimeBase), MEM_RESERVE);
    CHECK_EQ(StateOf(kArenaBase), MEM_RESERVE);
    CHECK_EQ(StateOf(kArenaBase + kArenaSize - 0x1000), MEM_RESERVE);
    CHECK_EQ(GetStats().reserved, 0);
    CHECK_EQ(GetStats().committed, 0);
    CHECK_EQ(GetStats().commit_limit, 12_GB);
    CHECK(!IsReserved(kArenaBase, kPageSize)); // the areas themselves are not "reserved ranges"

    TestSupport::Section("Reserve without a hint: lowest free range of the arena");
    const u64 a = Reserve(0, kPageSize, 0, false);
    CHECK_EQ(a, kArenaBase);
    const u64 b = Reserve(0, 1, 0, false); // the size is rounded up to one PS4 page
    CHECK_EQ(b, kArenaBase + kPageSize);
    CHECK(IsReserved(b, kPageSize));
    CHECK(!IsReserved(b, kPageSize + 1));
    CHECK(IsReserved(a, 2 * kPageSize)); // a and b together
    CHECK_EQ(GetStats().reserved, 2 * kPageSize);
    CHECK_EQ(Reserve(0, 0, 0, false), 0);              // empty
    CHECK_EQ(Reserve(0, kPageSize, 0x6000, false), 0); // alignment is not a power of two
    CHECK_EQ(Reserve(0, kArenaSize + kPageSize, 0, false), 0);

    TestSupport::Section("Reserve: alignment");
    const u64 c = Reserve(0, 3 * kPageSize, 1_MB, false);
    CHECK_EQ(c, kArenaBase + 1_MB);
    CHECK_EQ(c % 1_MB, 0);
    const u64 d = Reserve(0, kPageSize, 0x1000, false); // below the PS4 page: raised to it
    CHECK_EQ(d, kArenaBase + 2 * kPageSize);
    const u64 e = Reserve(0, kPageSize, 1_GB, false);
    CHECK_EQ(e, kArenaBase + 1_GB);

    TestSupport::Section("Reserve with a hint");
    const u64 hint = kArenaBase + 8_GB;
    CHECK_EQ(Reserve(hint, 2 * kPageSize, 0, false), hint);                 // free: exactly there
    CHECK_EQ(Reserve(hint, kPageSize, 0, false), hint + 2 * kPageSize);     // taken: next free above
    CHECK_EQ(Reserve(hint + 0x1000, kPageSize, 0, false), hint + 3 * kPageSize); // hint rounded up
    CHECK_EQ(Reserve(hint, kPageSize, 2_MB, false), hint + 2_MB);           // above, aligned
    // A hint outside the three areas (what a PS4 program would pass) lands in the arena.
    const u64 f = Reserve(0x2'0000'0000ull, kPageSize, 0, false);
    CHECK_EQ(f, kArenaBase + 3 * kPageSize);
    // A hint so high that nothing fits above it falls back to the lowest free range.
    const u64 g = Reserve(kArenaBase + kArenaSize - kPageSize, 2 * kPageSize, 0, false);
    CHECK_EQ(g, kArenaBase + 4 * kPageSize);
    // A hint inside the image area stays in the image area.
    const u64 h = Reserve(kImageBase + 0x4000'0000, kPageSize, 0, false);
    CHECK_EQ(h, kImageBase + 0x4000'0000);

    TestSupport::Section("Reserve at a fixed address, overlap refusal");
    const u64 fixed = kArenaBase + 16_GB;
    CHECK_EQ(Reserve(fixed, 4 * kPageSize, 0, true), fixed);
    CHECK_EQ(Reserve(fixed, 4 * kPageSize, 0, true), 0);                     // same range
    CHECK_EQ(Reserve(fixed - kPageSize, 2 * kPageSize, 0, true), 0);         // overlaps the start
    CHECK_EQ(Reserve(fixed + 3 * kPageSize, 2 * kPageSize, 0, true), 0);     // overlaps the end
    CHECK_EQ(Reserve(fixed + kPageSize, kPageSize, 0, true), 0);             // inside
    CHECK_EQ(Reserve(fixed - kPageSize, 6 * kPageSize, 0, true), 0);         // around
    CHECK_EQ(Reserve(fixed + 4 * kPageSize, kPageSize, 0, true), fixed + 4 * kPageSize); // right after
    CHECK_EQ(Reserve(fixed - kPageSize, kPageSize, 0, true), fixed - kPageSize);         // right before
    CHECK(IsReserved(fixed - kPageSize, 6 * kPageSize));
    CHECK_EQ(Reserve(fixed + 0x1000, kPageSize, 0, true), 0);                // not a PS4 page boundary
    CHECK_EQ(Reserve(0, kPageSize, 0, true), 0);
    // The image area takes the executable at its start and libraries further up.
    CHECK_EQ(Reserve(kImageBase, 0x7fa8000, 0, true), kImageBase);
    CHECK_EQ(Reserve(kImageBase + 0x800'0000, 0xf8000, 0, true), kImageBase + 0x800'0000);
    CHECK_EQ(Reserve(kImageBase + 0x7fa4000, kPageSize, 0, true), 0);
    // A range may not run from one area into the next, or from outside into an area.
    CHECK_EQ(Reserve(kImageBase + kImageSize - kPageSize, 2 * kPageSize, 0, true), 0);
    CHECK_EQ(Reserve(kImageBase - kPageSize, 2 * kPageSize, 0, true), 0);
    CHECK_EQ(Reserve(kArenaBase + kArenaSize - kPageSize, 2 * kPageSize, 0, true), 0);

    TestSupport::Section("Commit, contents, statistics");
    const u64 committed_before = GetStats().committed;
    CHECK_EQ(StateOf(a), MEM_RESERVE);
    CHECK(Commit(a, kPageSize, kRead | kWrite));
    CHECK_EQ(StateOf(a), MEM_COMMIT);
    CHECK_EQ(ProtectionOf(a), PAGE_READWRITE);
    CHECK(AllZero(a, kPageSize));
    std::memset(Bytes(a), 0xAB, kPageSize);
    CHECK_EQ(GetStats().committed, committed_before + kPageSize);
    CHECK(Commit(a, kPageSize, kRead | kWrite)); // again: nothing new, contents stay
    CHECK_EQ(GetStats().committed, committed_before + kPageSize);
    CHECK_EQ(Bytes(a)[100], 0xAB);
    CHECK(!Commit(kArenaBase + 32_GB, kPageSize, kRead)); // not reserved
    CHECK(!Commit(g + kPageSize, 2 * kPageSize, kRead)); // starts at the last page of g and runs into a hole
    CHECK(!Commit(a, 0, kRead));
    CHECK_EQ(StateOf(kArenaBase + 32_GB), MEM_RESERVE);   // still only address space of the area

    TestSupport::Section("Commit works on 4 KiB pages");
    CHECK(Commit(c + 0x1000, 0x1000, kRead));
    CHECK_EQ(StateOf(c), MEM_RESERVE);
    CHECK_EQ(StateOf(c + 0x1000), MEM_COMMIT);
    CHECK_EQ(ProtectionOf(c + 0x1000), PAGE_READONLY);
    CHECK_EQ(StateOf(c + 0x2000), MEM_RESERVE);
    CHECK_EQ(GetStats().committed, committed_before + kPageSize + 0x1000);
    CHECK(Commit(c + 0x1800, 0x1000, kRead | kWrite)); // touches two host pages: both are rounded in
    CHECK_EQ(StateOf(c + 0x2000), MEM_COMMIT);
    CHECK_EQ(ProtectionOf(c + 0x1000), PAGE_READWRITE);
    CHECK_EQ(GetStats().committed, committed_before + kPageSize + 0x2000);
    CHECK(Decommit(c + 0x1000, 0x1000));
    CHECK_EQ(StateOf(c + 0x1000), MEM_RESERVE);
    CHECK_EQ(StateOf(c + 0x2000), MEM_COMMIT);
    CHECK_EQ(GetStats().committed, committed_before + kPageSize + 0x1000);
    CHECK(Decommit(c, 3 * kPageSize)); // mixed committed / empty pages
    CHECK_EQ(GetStats().committed, committed_before + kPageSize);

    TestSupport::Section("Protect");
    CHECK(Protect(a, kPageSize, kRead));
    CHECK_EQ(ProtectionOf(a), PAGE_READONLY);
    CHECK_EQ(Bytes(a)[5], 0xAB);
    CHECK(Protect(a, kPageSize, kNone));
    CHECK_EQ(ProtectionOf(a), PAGE_NOACCESS);
    CHECK(Protect(a, kPageSize, kRead | kExec));
    CHECK_EQ(ProtectionOf(a), PAGE_EXECUTE_READ);
    CHECK(Protect(a, kPageSize, kExec));
    CHECK_EQ(ProtectionOf(a), PAGE_EXECUTE_READ);
    CHECK(Protect(a, kPageSize, kRead | kWrite | kExec));
    CHECK_EQ(ProtectionOf(a), PAGE_EXECUTE_READWRITE);
    CHECK(Protect(a, kPageSize, kWrite | 0x30)); // GPU bits are ignored; write implies read here
    CHECK_EQ(ProtectionOf(a), PAGE_READWRITE);
    CHECK(Protect(a + 0x1000, 0x2000, kRead)); // part of a PS4 page
    CHECK_EQ(ProtectionOf(a), PAGE_READWRITE);
    CHECK_EQ(ProtectionOf(a + 0x1000), PAGE_READONLY);
    CHECK_EQ(ProtectionOf(a + 0x3000), PAGE_READWRITE);
    CHECK(Protect(a, kPageSize, kRead | kWrite));
    CHECK(!Protect(b, kPageSize, kRead));     // reserved but holds no memory
    CHECK(!Protect(a, 2 * kPageSize, kRead)); // second half holds no memory
    CHECK_EQ(ProtectionOf(a), PAGE_READWRITE);
    CHECK(!Protect(kArenaBase + 32_GB, kPageSize, kRead));

    TestSupport::Section("Decommit");
    CHECK(Decommit(a, kPageSize));
    CHECK_EQ(StateOf(a), MEM_RESERVE);
    CHECK(IsReserved(a, kPageSize));
    CHECK_EQ(GetStats().committed, committed_before);
    CHECK(Decommit(a, kPageSize)); // nothing left to give back: still fine
    CHECK(Commit(a, kPageSize, kRead | kWrite));
    CHECK(AllZero(a, kPageSize)); // the 0xAB bytes are gone
    CHECK(!Decommit(kArenaBase + 32_GB, kPageSize));

    TestSupport::Section("Release");
    const u64 reserved_before = GetStats().reserved;
    CHECK(Release(a, kPageSize));
    CHECK(!IsReserved(a, kPageSize));
    CHECK_EQ(StateOf(a), MEM_RESERVE); // the area keeps its address space, the memory is gone
    CHECK_EQ(GetStats().committed, committed_before);
    CHECK_EQ(GetStats().reserved, reserved_before - kPageSize);
    CHECK(!Release(a, kPageSize));                 // twice
    CHECK(!Release(kArenaBase + 32_GB, kPageSize)); // never reserved
    CHECK(!Release(b + 0x1000, kPageSize));        // not a PS4 page boundary
    CHECK(!Commit(a, kPageSize, kRead));
    CHECK_EQ(Reserve(0, kPageSize, 0, false), a);  // the lowest free range is that one again
    // Part of a range: the rest stays reserved and usable.
    const u64 big = kArenaBase + 20_GB;
    CHECK_EQ(Reserve(big, 8 * kPageSize, 0, true), big);
    CHECK(Commit(big, 8 * kPageSize, kRead | kWrite));
    Bytes(big)[0] = 1;
    Bytes(big + 7 * kPageSize)[0] = 7;
    CHECK(Release(big + 2 * kPageSize, 3 * kPageSize));
    CHECK(IsReserved(big, 2 * kPageSize));
    CHECK(!IsReserved(big + 2 * kPageSize, kPageSize));
    CHECK(!IsReserved(big + 4 * kPageSize, kPageSize));
    CHECK(IsReserved(big + 5 * kPageSize, 3 * kPageSize));
    CHECK(!IsReserved(big, 8 * kPageSize));
    CHECK_EQ(StateOf(big + 3 * kPageSize), MEM_RESERVE);
    CHECK_EQ(Bytes(big)[0], 1);
    CHECK_EQ(Bytes(big + 7 * kPageSize)[0], 7);
    CHECK(!Release(big, 8 * kPageSize)); // has a hole now: refused as a whole
    CHECK_EQ(Reserve(big + 2 * kPageSize, 3 * kPageSize, 0, true), big + 2 * kPageSize);
    CHECK(Commit(big + 2 * kPageSize, 3 * kPageSize, kRead | kWrite));
    CHECK(AllZero(big + 2 * kPageSize, 3 * kPageSize));
    CHECK(Release(big, 8 * kPageSize));
    CHECK_EQ(GetStats().committed, committed_before);
    CHECK(Release(b, 1)); // the size is rounded up like Reserve's
    CHECK(!IsReserved(b, kPageSize));

    TestSupport::Section("Commit limit");
    const u64 lim = kArenaBase + 24_GB;
    CHECK_EQ(Reserve(lim, 4 * kPageSize, 0, true), lim);
    const u64 base_committed = GetStats().committed;
    SetCommitLimit(base_committed + 2 * kPageSize);
    CHECK_EQ(GetStats().commit_limit, base_committed + 2 * kPageSize);
    CHECK(Commit(lim, 2 * kPageSize, kRead | kWrite));
    const u32 errors_before = TestSupport::LogCount(Log::Level::Error);
    CHECK(!Commit(lim + 2 * kPageSize, kPageSize, kRead | kWrite));
    CHECK_EQ(TestSupport::LogCount(Log::Level::Error), errors_before + 1);
    CHECK_EQ(StateOf(lim + 2 * kPageSize), MEM_RESERVE);
    CHECK_EQ(GetStats().committed, base_committed + 2 * kPageSize);
    CHECK(Commit(lim, 2 * kPageSize, kRead)); // already committed pages cost nothing
    CHECK(!Commit(lim + kPageSize, 2 * kPageSize, kRead)); // one old page, one new: over the limit
    CHECK(Decommit(lim, kPageSize));
    CHECK(Commit(lim + 2 * kPageSize, kPageSize, kRead | kWrite)); // room again
    SetCommitLimit(12_GB);
    CHECK(Commit(lim, 4 * kPageSize, kRead | kWrite));
    CHECK(Release(lim, 4 * kPageSize));
    CHECK_EQ(GetStats().committed, base_committed);

    TestSupport::Section("ReserveRuntime");
    const u64 r1 = ReserveRuntime(0x30, 0);
    CHECK_EQ(r1, kRuntimeBase);
    const u64 r2 = ReserveRuntime(kPageSize + 1, 0);
    CHECK_EQ(r2, kRuntimeBase + kPageSize);
    const u64 r3 = ReserveRuntime(kPageSize, 0x10000);
    CHECK_EQ(r3, kRuntimeBase + 0x10000);
    CHECK(IsReserved(r1, kPageSize));
    CHECK(IsReserved(r2, 2 * kPageSize));
    CHECK(Commit(r1, kPageSize, kRead | kWrite | kExec));
    CHECK_EQ(ProtectionOf(r1), PAGE_EXECUTE_READWRITE);
    // A fixed reservation in its way is stepped over.
    CHECK_EQ(Reserve(r3 + kPageSize, 2 * kPageSize, 0, true), r3 + kPageSize);
    CHECK_EQ(ReserveRuntime(kPageSize, 0), r3 + 3 * kPageSize);
    // It never goes back to fill a range that was released.
    CHECK(Release(r2, 2 * kPageSize));
    CHECK_EQ(ReserveRuntime(kPageSize, 0), r3 + 4 * kPageSize);
    CHECK_EQ(ReserveRuntime(0, 0), 0);
    CHECK_EQ(ReserveRuntime(kPageSize, 0x6000), 0); // above the minimum but not a power of two
    CHECK_EQ(ReserveRuntime(kRuntimeSize + kPageSize, 0), 0);

    TestSupport::Section("Fixed address outside the three areas");
    const u64 out = 0x7'0000'4000ull; // below the image area, not on a 64 KiB boundary
    CHECK_EQ(StateOf(out), MEM_FREE);
    CHECK_EQ(Reserve(out, kPageSize, 0, true), out);
    CHECK_EQ(StateOf(out), MEM_RESERVE);
    CHECK_EQ(reinterpret_cast<u64>(Query(out).AllocationBase), 0x7'0000'0000ull); // the 64 KiB unit
    CHECK(IsReserved(out, kPageSize));
    CHECK(!IsReserved(out - kPageSize, kPageSize)); // same Windows reservation, but not ours to use
    CHECK(!Commit(out - kPageSize, kPageSize, kRead));
    CHECK_EQ(Reserve(out, kPageSize, 0, true), 0);
    // A second range in the same 64 KiB unit, and one that needs the next unit as well.
    const u64 out2 = out + kPageSize;
    CHECK_EQ(Reserve(out2, kPageSize, 0, true), out2);
    const u64 out3 = out + 2 * kPageSize; // 0x7'0000'C000 .. 0x7'0001'4000
    CHECK_EQ(Reserve(out3, 2 * kPageSize, 0, true), out3);
    CHECK(Commit(out, kPageSize, kRead | kWrite));
    CHECK(Commit(out2, 3 * kPageSize, kRead | kWrite)); // crosses two Windows reservations
    Bytes(out)[0] = 0x11;
    Bytes(out3 + 2 * kPageSize - 1)[0] = 0x22;
    CHECK(Protect(out2, 3 * kPageSize, kRead));
    CHECK_EQ(ProtectionOf(out2), PAGE_READONLY);
    CHECK_EQ(ProtectionOf(out3 + kPageSize), PAGE_READONLY);
    CHECK_EQ(ProtectionOf(out), PAGE_READWRITE);
    CHECK(Release(out, kPageSize));
    CHECK_EQ(StateOf(out), MEM_RESERVE);  // the unit is still used by out2
    CHECK_EQ(StateOf(out2), MEM_COMMIT);
    CHECK(Decommit(out2, 3 * kPageSize));
    CHECK(Release(out2, kPageSize));
    CHECK_EQ(StateOf(out), MEM_RESERVE);  // ... and by the first half of out3
    CHECK(Release(out3, 2 * kPageSize));
    CHECK_EQ(StateOf(out), MEM_FREE);     // both units went back to Windows
    CHECK_EQ(StateOf(0x7'0001'0000ull), MEM_FREE);
    // An address Windows cannot give (its own first 64 KiB) is refused with a warning.
    const u32 warns_before = TestSupport::LogCount(Log::Level::Warn);
    CHECK_EQ(Reserve(kPageSize, kPageSize, 0, true), 0);
    CHECK_EQ(TestSupport::LogCount(Log::Level::Warn), warns_before + 1);
    // Occupied by something else (this program's own image).
    const u64 self = AlignDown(reinterpret_cast<u64>(GetModuleHandleW(nullptr)), kPageSize);
    CHECK_EQ(Reserve(self, kPageSize, 0, true), 0);

    TestSupport::Section("Totals");
    const Stats stats = GetStats();
    std::printf("   reserved 0x%llx, committed 0x%llx, limit 0x%llx\n", stats.reserved, stats.committed,
                stats.commit_limit);
    CHECK_EQ(stats.committed, kPageSize); // only r1 holds memory now
    return TestSupport::Finish();
}

} // namespace

int main(int argc, char** argv) {
    bool occupied = false;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "-v") == 0) {
            TestSupport::SetVerbose(true);
        } else if (std::strcmp(argv[i], "occupied") == 0) {
            occupied = true;
        }
    }
    return occupied ? RunOccupied() : RunNormal();
}
