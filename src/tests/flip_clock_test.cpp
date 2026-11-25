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

} // namespace

void Hle::Register(const Export& entry) { Exports().push_back(entry); }
bool Log::Enabled(Level) { return false; }
void Log::Write(Level, const char*, const char*, ...) {}
s32* GuestThread::Errno() { static thread_local s32 error; return &error; }

const Config::Settings& Config::Get() {
    static const Settings settings{};
    return settings;
}

u64 AddrSpace::ReserveRuntime(u64, u64) {
    static u64 labels[kPageSize / sizeof(u64)]{};
    return reinterpret_cast<u64>(labels);
}
bool AddrSpace::Commit(u64, u64, u32) { return true; }

int main() {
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
    return passed ? 0 : 1;
}
