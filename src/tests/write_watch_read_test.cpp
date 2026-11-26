// SPDX-License-Identifier: GPL-3.0-or-later
// Does a look at the written pages (GetWriteWatch with reset) made while a read from disk is on its
// way lose the bytes of that read? It does on Windows: the page is noted as written when the read
// takes hold of it, and not again when the bytes arrive. This program shows it, and shows that
// writing each page once more after the read (the port's NoteWritten in src\kernel\fs.cpp) cures it.
// It reads the way the port does: FILE_FLAG_OVERLAPPED, buffered, then GetOverlappedResult.
// The file must not be in Windows' cache, so use a large file and a fresh offset for each run.
//
//   .\tools\check.ps1 -Exe out\t\write_watch_read_test.exe src\tests\write_watch_read_test.cpp
//   out\t\write_watch_read_test.exe <file> <read MiB> <trials> <first offset MiB>          looks during the read: loses
//   out\t\write_watch_read_test.exe <file> <read MiB> <trials> <first offset MiB> nolook   control: loses nothing
//   out\t\write_watch_read_test.exe <file> <read MiB> <trials> <first offset MiB> touch    with the cure: loses nothing
#include <windows.h>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <thread>
#include <vector>

int main(int argc, char** argv) {
    if (argc < 5) {
        std::printf("usage: watch_read_test <file> <read MiB> <trials> <first offset MiB>\n");
        return 2;
    }
    const size_t bytes = static_cast<size_t>(std::atoi(argv[2])) << 20;
    const int trials = std::atoi(argv[3]);
    unsigned long long offset = static_cast<unsigned long long>(std::atoi(argv[4])) << 20;
    const size_t pages = bytes / 4096;
    const bool look_during = argc < 6 || std::strcmp(argv[5], "nolook") != 0; // control: only the look after the read
    const bool touch = argc >= 6 && std::strcmp(argv[5], "touch") == 0; // the proposed fix: touch each page after the read
    HANDLE file = CreateFileA(argv[1], GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                              OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OVERLAPPED, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        std::printf("open failed %lu\n", GetLastError());
        return 2;
    }
    int total_pending = 0, total_lost_trials = 0;
    size_t total_lost = 0, total_taken_early = 0, total_touched = 0, total_touched_nonzero = 0;
    for (int t = 0; t < trials; ++t, offset += bytes) {
        unsigned char* buf = static_cast<unsigned char*>(
            VirtualAlloc(nullptr, bytes, MEM_RESERVE | MEM_COMMIT | MEM_WRITE_WATCH, PAGE_READWRITE));
        std::vector<unsigned char> card(bytes, 0); // the port's copy: bytes taken when a look found the page
        std::memset(buf, 0, bytes);                // committed and zero, as the game's block was
        ResetWriteWatch(buf, bytes);
        std::vector<void*> found(pages);
        std::atomic<bool> done{false};
        size_t taken_early = 0;
        // The looks run on a thread of their own, as the port's render thread and its early whole look do.
        std::thread looker([&] {
            while (look_during && !done.load()) {
                ULONG_PTR count = found.size();
                DWORD granularity = 0;
                if (GetWriteWatch(WRITE_WATCH_FLAG_RESET, buf, bytes, found.data(), &count, &granularity) == 0) {
                    for (ULONG_PTR i = 0; i < count; ++i) {
                        unsigned char* page = static_cast<unsigned char*>(found[i]);
                        std::memcpy(card.data() + (page - buf), page, 4096);
                    }
                    taken_early += count;
                }
                YieldProcessor();
            }
        });
        OVERLAPPED ov{};
        ov.Offset = static_cast<DWORD>(offset);
        ov.OffsetHigh = static_cast<DWORD>(offset >> 32);
        ov.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        DWORD got = 0;
        LARGE_INTEGER f, a, b;
        QueryPerformanceFrequency(&f);
        QueryPerformanceCounter(&a);
        BOOL ok = ReadFile(file, buf, static_cast<DWORD>(bytes), &got, &ov);
        const bool pending = !ok && GetLastError() == ERROR_IO_PENDING;
        if (pending) {
            ok = GetOverlappedResult(file, &ov, &got, TRUE);
        }
        QueryPerformanceCounter(&b);
        done = true;
        looker.join();
        if (touch) { // the fix: one atomic no-op write per page, after the read is done
            for (size_t p = 0; p < got; p += 4096) {
                // OR with zero is folded into a plain load by the compiler. As the port's NoteWritten:
                // the byte is compare-exchanged with itself, a store that succeeds and changes nothing.
                const char value = *reinterpret_cast<volatile char*>(buf + p);
                _InterlockedCompareExchange8(reinterpret_cast<char*>(buf + p), value, value);
                ++total_touched;
                total_touched_nonzero += value != 0 ? 1 : 0;
            }
        }
        if (argc >= 6 && std::strcmp(argv[5], "probe") == 0) { // what a later write to such a page does
            ULONG_PTR n1 = found.size(); DWORD g1 = 0;
            GetWriteWatch(0, buf, bytes, found.data(), &n1, &g1);
            volatile unsigned char* v = buf;
            v[0] = static_cast<unsigned char>(v[0] + 1); // a plain write that changes the byte
            ULONG_PTR n2 = found.size();
            GetWriteWatch(0, buf, bytes, found.data(), &n2, &g1);
            ResetWriteWatch(buf, bytes);
            v[4096] = static_cast<unsigned char>(v[4096] + 1);
            ULONG_PTR n3 = found.size();
            GetWriteWatch(0, buf, bytes, found.data(), &n3, &g1);
            Sleep(20);
            v[8192] = static_cast<unsigned char>(v[8192] + 1);
            ULONG_PTR n4 = found.size();
            GetWriteWatch(0, buf, bytes, found.data(), &n4, &g1);
            std::printf("  probe: marked before %lu, after a changing write to page 0: %lu; after a reset and a write to page 1: %lu; "
                        "20 ms later a write to page 2: %lu\n", (unsigned long)n1, (unsigned long)n2, (unsigned long)n3, (unsigned long)n4);
            v[0] = static_cast<unsigned char>(v[0] - 1); v[4096] = static_cast<unsigned char>(v[4096] - 1); v[8192] = static_cast<unsigned char>(v[8192] - 1);
        }
        // The look after the read: what it still finds goes to the copy too.
        ULONG_PTR count = found.size();
        DWORD granularity = 0;
        size_t taken_after = 0;
        if (GetWriteWatch(WRITE_WATCH_FLAG_RESET, buf, bytes, found.data(), &count, &granularity) == 0) {
            for (ULONG_PTR i = 0; i < count; ++i) {
                unsigned char* page = static_cast<unsigned char*>(found[i]);
                std::memcpy(card.data() + (page - buf), page, 4096);
            }
            taken_after = count;
        }
        size_t lost = 0, first_lost = ~size_t(0);
        for (size_t p = 0; p < pages; ++p) {
            if (std::memcmp(card.data() + p * 4096, buf + p * 4096, 4096) != 0) {
                ++lost;
                first_lost = first_lost == ~size_t(0) ? p : first_lost;
            }
        }
        const double ms = static_cast<double>(b.QuadPart - a.QuadPart) * 1000.0 / f.QuadPart;
        std::printf("trial %2d offset %5llu MiB: %s %.2f ms, %lu bytes; pages taken during the read %zu, after it %zu; "
                    "pages whose bytes the copy lacks %zu of %zu (first %zd)\n",
                    t, offset >> 20, pending ? "pending" : "at once", ms, got, taken_early, taken_after, lost, pages,
                    lost ? static_cast<ptrdiff_t>(first_lost) : -1);
        total_pending += pending ? 1 : 0;
        total_lost += lost;
        total_lost_trials += lost ? 1 : 0;
        total_taken_early += taken_early;
        CloseHandle(ov.hEvent);
        VirtualFree(buf, 0, MEM_RELEASE);
        (void)ok;
    }
    std::printf("summary: %d trials, %d went pending, %zu pages taken during reads, %d trials lost bytes, %zu pages lost\n",
                trials, total_pending, total_taken_early, total_lost_trials, total_lost);
    if (touch) {
        std::printf("touched %zu pages, %zu of them with a first byte that is not zero\n", total_touched,
                    total_touched_nonzero);
    }
    CloseHandle(file);
    return total_lost ? 1 : 0;
}
