// SPDX-License-Identifier: GPL-3.0-or-later
// tools\check.ps1 -Exe out\timed-wait\test.exe src\tests\timed_wait_test.cpp
//     src\kernel\sync.cpp src\kernel\pthread.cpp

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <string_view>
#include <thread>
#include <type_traits>
#include <vector>

#include <windows.h>

#include "base/log.h"
#include "hle/hle.h"
#include "kernel/equeue.h"
#include "kernel/sync_internal.h"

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

void Require(bool condition, const char* message) {
    if (!condition) {
        std::fprintf(stderr, "FAIL: %s\n", message);
        std::exit(2);
    }
}

using Kernel::Sync::MonotonicNs;
using Kernel::Sync::WaitSignal;
static_assert(!std::is_copy_constructible_v<WaitSignal> && !std::is_copy_assignable_v<WaitSignal>);
static_assert(!std::is_move_constructible_v<WaitSignal> && !std::is_move_assignable_v<WaitSignal>);
constexpr u32 kTimeoutUs = 250;
constexpr s32 kTimedOut = Kernel::SceError(Kernel::kETIMEDOUT);
std::atomic<u32> g_cond_destroy_warnings{0};
void* g_cond_destroy_caller = nullptr;

template <typename Call>
bool CheckTimeout(const char* name, Call wait) {
    std::array<u64, 41> elapsed{};
    for (u64& ns : elapsed) {
        const u64 start = MonotonicNs();
        const s32 result = wait(kTimeoutUs);
        ns = MonotonicNs() - start;
        Require(result == kTimedOut && ns >= kTimeoutUs * 1000, "wrong or early timeout");
    }
    std::sort(elapsed.begin(), elapsed.end());
    const u64 median = elapsed[elapsed.size() / 2] / 1000;
    const u64 p90 = elapsed[elapsed.size() * 9 / 10] / 1000;
    const bool passed = median < 750;
    std::printf("%s: %s timeout of %u us, median %llu us, p90 %llu us\n",
                passed ? "PASS" : "FAIL", name, kTimeoutUs, median, p90);
    return passed;
}

template <typename Wait, typename Wake>
void CheckWake(Wait wait, Wake wake) {
    std::thread notifier([&] {
        Sleep(15);
        Require(wake() == 0, "notification failed");
    });
    Require(wait(500'000) == 0, "notification did not end the timed wait");
    notifier.join();
}

} // namespace

void Hle::Register(const Export& entry) { Exports().push_back(entry); }
bool Log::Enabled(Level) { return false; }
void Log::Write(Level level, const char* channel, const char* format, ...) {
    if (level == Level::Warn && std::string_view(channel) == "kernel.thread" &&
        std::string_view(format).starts_with("scePthreadCondDestroy(")) {
        ++g_cond_destroy_warnings;
        if (std::string_view(format).ends_with("guest caller %p")) {
            va_list args;
            va_start(args, format);
            static_cast<void>(va_arg(args, void*));
            static_cast<void>(va_arg(args, u32));
            g_cond_destroy_caller = va_arg(args, void*);
            va_end(args);
        }
    }
}

namespace GuestThread {
Thread* Current() { return nullptr; }
const char* Name(const Thread*) { return "test"; }
Thread* Create(const Params&, std::string*) { return nullptr; }
bool Join(Thread*, void**) { return false; }
void Detach(Thread*) {}
[[noreturn]] void Exit(void*) { std::abort(); }
s32* Errno() { static thread_local s32 error; return &error; }
void*& UserData(Thread*) { static thread_local void* data; return data; }
void* NativeHandle(Thread*) { return nullptr; }
u64 StackBase(const Thread*) { return 0; }
u64 StackSize(const Thread*) { return 0; }
} // namespace GuestThread

int main() {
    const auto create_sema = Import<s32(PS4_ABI*)(void**, const char*, u32, s32, s32, const void*)>(
        "sceKernelCreateSema");
    const auto wait_sema = Import<s32(PS4_ABI*)(void*, s32, u32*)>("sceKernelWaitSema");
    const auto signal_sema = Import<s32(PS4_ABI*)(void*, s32)>("sceKernelSignalSema");
    const auto create_flag = Import<s32(PS4_ABI*)(void**, const char*, u32, u64, const void*)>(
        "sceKernelCreateEventFlag");
    const auto wait_flag = Import<s32(PS4_ABI*)(void*, u64, u32, u64*, u32*)>("sceKernelWaitEventFlag");
    const auto set_flag = Import<s32(PS4_ABI*)(void*, u64)>("sceKernelSetEventFlag");
    const auto create_queue = Import<s32(PS4_ABI*)(void**, const char*)>("sceKernelCreateEqueue");
    const auto wait_queue = Import<s32(PS4_ABI*)(void*, Kernel::Equeue::Event*, s32, s32*, u32*)>(
        "sceKernelWaitEqueue");
    const auto add_event = Import<s32(PS4_ABI*)(void*, s32)>("sceKernelAddUserEvent");
    const auto fire_event = Import<s32(PS4_ABI*)(void*, s32, void*)>("sceKernelTriggerUserEvent");
    using Init = s32(PS4_ABI*)(void**, const void*, const char*);
    using SyncCall = s32(PS4_ABI*)(void**);
    const auto init_mutex = Import<Init>("scePthreadMutexInit");
    const auto init_cond = Import<Init>("scePthreadCondInit");
    const auto destroy_cond = Import<SyncCall>("scePthreadCondDestroy");
    const auto lock = Import<SyncCall>("scePthreadMutexLock");
    const auto unlock = Import<SyncCall>("scePthreadMutexUnlock");
    const auto signal_cond = Import<SyncCall>("scePthreadCondSignal");
    const auto broadcast_cond = Import<SyncCall>("scePthreadCondBroadcast");
    const auto wait_cond = Import<s32(PS4_ABI*)(void**, void**)>("scePthreadCondWait");
    const auto timedwait_cond = Import<s32(PS4_ABI*)(void**, void**, u32)>("scePthreadCondTimedwait");

    void* sema = nullptr;
    void* flag = nullptr;
    void* queue = nullptr;
    void* mutex = nullptr;
    void* cond = nullptr;
    Require(create_sema(&sema, "test", 0, 0, 1, nullptr) == 0, "create semaphore");
    Require(create_flag(&flag, "test", 0, 0, nullptr) == 0, "create event flag");
    Require(create_queue(&queue, "test") == 0 && add_event(queue, 42) == 0, "create event source");
    Require(init_mutex(&mutex, nullptr, "test") == 0 && init_cond(&cond, nullptr, "test") == 0,
            "create condition variable and mutex");

    const auto sema_wait = [&](u32 timeout) {
        const s32 result = wait_sema(sema, 1, &timeout);
        Require(result != kTimedOut || timeout == 0, "semaphore timeout writeback");
        return result;
    };
    const auto flag_wait = [&](u32 timeout) {
        u64 bits = 0;
        const s32 result = wait_flag(flag, 4, 0x21, &bits, &timeout);
        Require(result != kTimedOut || timeout == 0, "event flag timeout writeback");
        Require(result != 0 || bits == 4, "event flag payload");
        return result;
    };
    const auto queue_wait = [&](u32 timeout) {
        Kernel::Equeue::Event event{};
        s32 count = -1;
        const s32 result = wait_queue(queue, &event, 1, &count, &timeout);
        Require(result != kTimedOut || count == 0, "event queue timeout event count");
        Require(result != 0 || (count == 1 && event.ident == 42), "event queue payload");
        return result;
    };

    bool passed = CheckTimeout("sceKernelWaitSema", sema_wait);
    passed &= CheckTimeout("sceKernelWaitEventFlag", flag_wait);
    passed &= CheckTimeout("sceKernelWaitEqueue", queue_wait);
    Require(lock(&mutex) == 0, "lock before condition timeouts");
    passed &= CheckTimeout("scePthreadCondTimedwait", [&](u32 timeout) {
        return timedwait_cond(&cond, &mutex, timeout);
    });
    Require(unlock(&mutex) == 0, "condition timeout reacquired the mutex");

    CheckWake(sema_wait, [&] { return signal_sema(sema, 1); });
    CheckWake(flag_wait, [&] { return set_flag(flag, 4); });
    CheckWake(queue_wait, [&] { return fire_event(queue, 42, nullptr); });

    std::atomic<u32> ready{0};
    std::atomic<u32> awake{0};
    const auto cond_waiter = [&](bool timed) {
        Require(lock(&mutex) == 0, "condition waiter lock");
        ++ready;
        ready.notify_one();
        const s32 result = timed ? timedwait_cond(&cond, &mutex, 2'000'000) : wait_cond(&cond, &mutex);
        Require(result == 0, "condition signal or broadcast");
        ++awake;
        awake.notify_one();
        Require(unlock(&mutex) == 0, "condition wake reacquired the mutex");
    };
    std::thread timed(cond_waiter, true);
    std::thread untimed(cond_waiter, false);
    for (u32 seen = ready.load(); seen < 2; seen = ready.load()) {
        ready.wait(seen);
    }
    Require(lock(&mutex) == 0 && signal_cond(&cond) == 0 && unlock(&mutex) == 0, "signal one waiter");
    awake.wait(0);
    // One or two: a condition wait may wake without a signal (POSIX allows it, and the port's does
    // when its Windows wait returns early), so the second waiter can be up before the broadcast. It
    // failed about once in 60 runs when it asked for exactly one (job 14, 26/11/2026).
    Require(lock(&mutex) == 0, "the mutex after the signal");
    const u32 woke = awake.load();
    Require(woke == 1 || woke == 2, "one condition waiter woke (two if one woke on its own)");
    Require(broadcast_cond(&cond) == 0 && unlock(&mutex) == 0, "broadcast to the other waiter");
    timed.join();
    untimed.join();
    Require(awake.load() == 2, "both condition waiters finished");
    std::puts("PASS: timed notifications, mixed condition signal and broadcast, mutex reacquisition");

    ready = 0;
    constexpr u32 kDestroyTimeoutUs = 500'000;
    std::thread old_waiter([&] {
        Require(lock(&mutex) == 0, "condition waiter lock before destroy");
        ready = 1;
        ready.notify_one();
        const u64 start = MonotonicNs();
        Require(timedwait_cond(&cond, &mutex, kDestroyTimeoutUs) == kTimedOut,
                "destroyed condition waiter timed out");
        Require(MonotonicNs() - start >= kDestroyTimeoutUs * 1000ull,
                "destroyed condition waiter waited until its deadline");
        Require(unlock(&mutex) == 0, "destroyed condition waiter reacquired the mutex");
    });
    ready.wait(0);
    // The waiter can release the mutex only after registering with the old condition.
    Require(lock(&mutex) == 0, "lock after the condition waiter registered");
    Require(destroy_cond(&cond) == 0, "condition destroy succeeds with a waiter");
    const s32 invalid = Kernel::SceError(Kernel::kEINVAL);
    Require(signal_cond(&cond) == invalid && destroy_cond(&cond) == invalid &&
                wait_cond(&cond, &mutex) == invalid,
            "destroyed condition handle is invalid");
    Require(init_cond(&cond, nullptr, "reused") == 0 && broadcast_cond(&cond) == 0,
            "reuse the condition handle while an old waiter is registered");
    Require(unlock(&mutex) == 0, "unlock after condition destroy");
    old_waiter.join();
    Require(destroy_cond(&cond) == 0, "destroy the reinitialized condition");
    Require(g_cond_destroy_warnings.load() == 1, "warn once when destroying with an active waiter");
    Require(g_cond_destroy_caller != nullptr, "condition destroy warning includes the guest return address");
    std::puts("PASS: condition destroy leaves the old waiter to time out and permits handle reuse");
    return passed ? 0 : 1;
}
