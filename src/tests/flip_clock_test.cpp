// SPDX-License-Identifier: GPL-3.0-or-later
// tools\check.ps1 -Exe out\flip-clock\test.exe src\tests\flip_clock_test.cpp
//     src\kernel\time.cpp src\kernel\sync.cpp src\libs\videoout.cpp

#include <cstdio>
#include <cstdlib>
#include <string_view>
#include <vector>

#include <windows.h>

#include "base/log.h"
#include "core/addrspace.h"
#include "core/guest_thread.h"
#include "core/runtime.h"
#include "hle/hle.h"
#include "libs/flip_cadence.h"
#include "libs/videoout.h"

namespace {

std::vector<Hle::Export>& Exports() {
    static std::vector<Hle::Export> exports;
    return exports;
}

template <typename Function>
Function Import(std::string_view name) {
    for (const auto& entry : Exports()) {
        if (entry.name == name) {
            return reinterpret_cast<Function>(entry.address);
        }
    }
    std::fprintf(stderr, "Missing import %.*s\n", static_cast<int>(name.size()), name.data());
    std::exit(2);
}

struct FlipStatus {
    u64 count;
    u64 process_time;
    u64 tsc;
    s64 argument;
    u64 submit_tsc;
    u64 reserved;
    s32 gpu_pending, pending, buffer, padding;
};
static_assert(sizeof(FlipStatus) == 64);

Config::Settings g_settings;

bool CheckPeriods() {
    constexpr u32 hz[] = {60, 240, 480};
    constexpr u64 unlimited[] = {16'683'350, 4'166'666, 2'083'333};
    constexpr u64 kCapped = 33'366'700;
    for (u32 i = 0; i < std::size(hz); ++i) {
        if (VideoOut::FlipPeriodNs(hz[i], 0) != unlimited[i] ||
            VideoOut::FlipPeriodNs(hz[i], 1) != kCapped ||
            VideoOut::FlipPeriodNs(hz[i], 2) != 50'050'050) {
            return false;
        }
    }
    return VideoOut::NextCappedFlipNs(0, kCapped) == kCapped &&
           VideoOut::NextCappedFlipNs(kCapped - 1, kCapped) == kCapped &&
           VideoOut::NextCappedFlipNs(kCapped, kCapped) == 2 * kCapped &&
           VideoOut::NextCappedFlipNs(5 * kCapped + 1, kCapped) == 6 * kCapped &&
           !VideoOut::CappedFlipTooLate(kCapped, kCapped - 1, kCapped) &&
           !VideoOut::CappedFlipTooLate(kCapped, kCapped + kCapped / 2, kCapped) &&
           VideoOut::CappedFlipTooLate(kCapped, kCapped + kCapped / 2 + 1, kCapped) &&
           VideoOut::CappedFlipTooLate(kCapped, 5 * kCapped + 1, kCapped);
}

} // namespace

void Hle::Register(const Export& entry) { Exports().push_back(entry); }
bool Log::Enabled(Level) { return false; }
void Log::Write(Level, const char*, const char*, ...) {}
s32* GuestThread::Errno() { static thread_local s32 error; return &error; }

const Config::Settings& Config::Get() { return g_settings; }

u64 AddrSpace::ReserveRuntime(u64, u64) {
    static u64 labels[kPageSize / sizeof(u64)]{};
    return reinterpret_cast<u64>(labels);
}
bool AddrSpace::Commit(u64, u64, u32) { return true; }

int main(int argc, char** argv) {
    if (!CheckPeriods()) {
        std::puts("FAIL: wrong period, capped slot or late-wake threshold");
        return 1;
    }
    if (argc == 2) {
        g_settings.vblank_hz = static_cast<u32>(std::atoi(argv[1]));
    }
    const auto process_time = Import<u64(PS4_ABI*)()>("sceKernelGetProcessTime");
    const auto open = Import<s32(PS4_ABI*)(s32, s32, s32, const void*)>("sceVideoOutOpen");
    const auto register_buffers = Import<s32(PS4_ABI*)(s32, s32, const u64*, s32, const void*)>(
        "sceVideoOutRegisterBuffers");
    const auto flip_status = Import<s32(PS4_ABI*)(s32, FlipStatus*)>("sceVideoOutGetFlipStatus");
    const s32 handle = open(0, 0, 0, nullptr);
    const u64 address = 0x10000;
    alignas(u64) const u32 attribute[10] = {0, 0, 0, 64, 64, 64};
    if (handle <= 0 || register_buffers(handle, 0, &address, 1, attribute) < 0) {
        std::puts("FAIL: could not register a display buffer");
        return 2;
    }
    Sleep(20); // Make the first-flip epoch visibly different from the process epoch.
    const u64 before = process_time();
    if (VideoOut::QueueFlip(handle, 0, 0, 42) != 0) {
        std::puts("FAIL: could not queue a flip");
        return 2;
    }
    VideoOut::FlipReady();
    FlipStatus status{};
    do {
        if (flip_status(handle, &status) != 0) {
            return 2;
        }
        if (status.count != 0) {
            break;
        }
        Sleep(1);
    } while (process_time() - before < 500'000);
    const u64 after = process_time();
    const bool passed = status.count == 1 && status.argument == 42 &&
                        before <= status.process_time && status.process_time <= after;
    std::printf("%s: count=%llu, process time before=%llu us, flip=%llu us, after=%llu us\n",
                passed ? "PASS" : "FAIL", status.count, before, status.process_time, after);
    if (!passed) {
        return 1;
    }
    if (argc != 2) {
        return 0;
    }

    const auto set_rate = Import<s32(PS4_ABI*)(s32, s32)>("sceVideoOutSetFlipRate");
    if (set_rate(handle, 1) != 0) {
        return 2;
    }
    constexpr u64 kQueued = 10;
    const u64 last_ticket = status.count + kQueued;
    for (u64 expected = status.count + 1; expected <= last_ticket; ++expected) {
        if (VideoOut::QueueFlip(handle, 0, 0, expected) != 0 || VideoOut::FlipReady(true) != expected) {
            std::puts("FAIL: marking a capped flip ready did not return its ticket");
            return 1;
        }
    }
    if (flip_status(handle, &status) != 0 || status.count >= last_ticket) {
        std::puts("FAIL: marking flips ready waited for presentation");
        return 1;
    }
    VideoOut::WaitForPresentation(last_ticket);
    if (flip_status(handle, &status) != 0 || status.count != last_ticket || status.argument != last_ticket) {
        std::puts("FAIL: the wait did not observe the last queued flip");
        return 1;
    }
    std::puts("PASS: capped tickets are handed back before presentation and wait in FIFO order");

    for (const int rate : {1, 2, 0}) {
        if (set_rate(handle, rate) != 0) {
            return 2;
        }
        // Queue one flip at a time. A capped waiter must observe its own completion before
        // returning. Rate zero has no such wait, so poll until the flip clock completes it.
        u64 first = 0;
        constexpr int kFlips = 10;
        for (int i = 0; i < kFlips; ++i) {
            const u64 expected = status.count + 1;
            if (VideoOut::QueueFlip(handle, 0, 0, i) != 0) {
                return 2;
            }
            const u64 ticket = VideoOut::FlipReady(true);
            if (ticket != (rate == 0 ? 0 : expected)) {
                std::puts("FAIL: unexpected presentation ticket");
                return 1;
            }
            if (ticket != 0) {
                VideoOut::WaitForPresentation(ticket);
            }
            const u64 deadline = process_time() + 500'000;
            do {
                if (flip_status(handle, &status) != 0) {
                    return 2;
                }
                if (status.count == expected) {
                    break;
                }
                if (rate != 0 || process_time() >= deadline) {
                    std::puts("FAIL: flip did not complete before the capped presentation returned");
                    return 1;
                }
                Sleep(0);
            } while (true);
            if (i == 0) {
                first = status.process_time;
            }
        }
        const double average_us = static_cast<double>(status.process_time - first) / (kFlips - 1);
        const double expected_us = VideoOut::FlipPeriodNs(g_settings.vblank_hz, rate) / 1000.0;
        const bool cadence_ok = average_us >= 0.85 * expected_us && average_us <= 1.5 * expected_us;
        std::printf("%s: %u Hz, rate %d, measured %.1f us, target %.1f us\n",
                    cadence_ok ? "PASS" : "FAIL", g_settings.vblank_hz, rate, average_us, expected_us);
        if (!cadence_ok) {
            return 1;
        }
    }
    return 0;
}
