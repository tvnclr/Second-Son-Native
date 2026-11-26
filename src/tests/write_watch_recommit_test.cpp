// SPDX-License-Identifier: GPL-3.0-or-later
// Does Windows' write watch note a page that was given back and committed again (it comes back as
// zeros, with no store by the program)? The port finds what the game changed in its memory with the
// write watch; if such a page is not noted, the card's copy keeps the old bytes of a page the game
// only reads afterwards. Not part of ssn.exe.
//
//   .\tools\check.ps1 -Exe out\t\write_watch_recommit_test.exe src\tests\write_watch_recommit_test.cpp
//   out\t\write_watch_recommit_test.exe
//
// Result on Windows 11 (26/11/2026): the page is not noted when it is committed again, but it is
// noted at the first access to it, a read included (the zero page is put there then). So a page the
// game reads or writes after getting it back reaches the card. Only a page that the game's processor
// side never touches again, and that only the card reads, would keep its old bytes on the card.
// A change of protection and back notes nothing, as it should.
#include <windows.h>

#include <cstdio>
#include <cstring>

namespace {

bool Written(void* page) {
    void* pages[4];
    ULONG_PTR count = 4;
    DWORD granularity = 0;
    if (GetWriteWatch(0, page, 0x1000, pages, &count, &granularity) != 0) {
        std::printf("GetWriteWatch failed: %lu\n", GetLastError());
        return false;
    }
    return count != 0;
}

} // namespace

int main() {
    const SIZE_T size = 0x10000;
    char* base = static_cast<char*>(VirtualAlloc(nullptr, size, MEM_RESERVE | MEM_WRITE_WATCH, PAGE_READWRITE));
    if (base == nullptr || VirtualAlloc(base, size, MEM_COMMIT, PAGE_READWRITE) == nullptr) {
        std::printf("FAIL: cannot get memory with a write watch: %lu\n", GetLastError());
        return 1;
    }
    std::memset(base, 0x5A, size);
    ResetWriteWatch(base, size);
    std::printf("after writing and resetting the watch: noted %d (0 expected), byte %02x\n", Written(base),
                static_cast<unsigned char>(base[0]));

    // Given back and committed again: the bytes are zero now, and the program stored nothing.
    VirtualFree(base, 0x1000, MEM_DECOMMIT);
    VirtualAlloc(base, 0x1000, MEM_COMMIT, PAGE_READWRITE);
    const bool noted_before_read = Written(base);
    const unsigned char byte = static_cast<unsigned char>(*static_cast<volatile char*>(base));
    const bool noted_after_read = Written(base);
    std::printf("after decommit and commit: noted before any access %d, byte read %02x, noted after the read %d\n",
                noted_before_read, byte, noted_after_read);

    // MEM_RESET (the pages may be thrown away) and a protection change, for completeness.
    std::memset(base + 0x2000, 0x5A, 0x1000);
    ResetWriteWatch(base, size);
    DWORD old = 0;
    VirtualProtect(base + 0x2000, 0x1000, PAGE_READONLY, &old);
    VirtualProtect(base + 0x2000, 0x1000, PAGE_READWRITE, &old);
    std::printf("after a protection change and back: noted %d\n", Written(base + 0x2000));

    std::printf("%s\n", noted_before_read || noted_after_read
                            ? "RESULT: Windows notes a page that was committed again"
                            : "RESULT: Windows does NOT note a page that was committed again: its zeros reach "
                              "the card only if something else notes the page");
    return 0;
}
