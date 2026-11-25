// SPDX-License-Identifier: GPL-3.0-or-later
#include <atomic>
#include <cstring>

#include <intrin.h>
#include <windows.h>

#include "base/log.h"
#include "core/guest_thread.h"
#include "hle/hle.h"
#include "kernel/errors.h"
#include "kernel/time.h"
#include "kernel/sync_internal.h"

// Clocks of the PS4 kernel.
//
// Facts this file rests on:
//
// * struct timespec is {s64 seconds, s64 nanoseconds}; struct timeval is {s64 seconds,
//   s64 microseconds}; time_t is 64 bits. Real time counts from 1 January 1970 UTC.
// * Clock ids are FreeBSD's: 0 real time, 1 virtual (user CPU time), 2 profiling (user + system),
//   4 monotonic, 5 uptime, 7 / 8 uptime precise / fast, 9 / 10 real time precise / fast,
//   11 / 12 monotonic precise / fast, 13 real time in whole seconds, 14 CPU time of the calling
//   thread, 15 CPU time of the process, 16..19 Sony's network clocks (real time here).
// * The game reads the processor's time-stamp counter itself (rdtsc) and asks
//   sceKernelGetTscFrequency how fast it ticks: the answer must be this machine's rate.
// * sceKernel functions return 0 or 0x80020000 | errno; the POSIX ones return -1 and set errno.
namespace Kernel::Time {
namespace {

constexpr const char* kLog = "kernel.time";

struct Timespec {
    s64 tv_sec;
    s64 tv_nsec;
};
static_assert(sizeof(Timespec) == 16);

struct Timeval {
    s64 tv_sec;
    s64 tv_usec;
};
static_assert(sizeof(Timeval) == 16);

struct Timezone {
    s32 tz_minuteswest;
    s32 tz_dsttime;
};
static_assert(sizeof(Timezone) == 8);

// What sceKernelConvertUtcToLocaltime reports besides the local time.
struct Timesec {
    s64 t;
    u32 west_sec; // seconds to add to UTC for standard local time
    u32 dst_sec;  // extra seconds while daylight saving time is on
};
static_assert(sizeof(Timesec) == 16);

// FreeBSD struct rusage: two timevals and fourteen 64-bit counters.
struct Rusage {
    Timeval ru_utime;
    Timeval ru_stime;
    s64 counters[14];
};
static_assert(sizeof(Rusage) == 144);

constexpr u64 kFiletimeToUnixEpoch = 116444736000000000ull; // 100 ns units, 1601 -> 1970

u64 FiletimeValue(const FILETIME& ft) {
    return (static_cast<u64>(ft.dwHighDateTime) << 32) | ft.dwLowDateTime;
}

// Nanoseconds since 1970, UTC.
u64 RealtimeNs() {
    FILETIME ft;
    GetSystemTimePreciseAsFileTime(&ft);
    return (FiletimeValue(ft) - kFiletimeToUnixEpoch) * 100;
}

const u64 g_process_start_ns = Sync::MonotonicNs();

Timespec FromNs(u64 ns) {
    return Timespec{static_cast<s64>(ns / 1'000'000'000ull), static_cast<s64>(ns % 1'000'000'000ull)};
}

bool CpuTimes(bool thread, u64* user_ns, u64* kernel_ns) {
    FILETIME created, exited, kernel, user;
    const BOOL ok = thread ? GetThreadTimes(GetCurrentThread(), &created, &exited, &kernel, &user)
                           : GetProcessTimes(GetCurrentProcess(), &created, &exited, &kernel, &user);
    if (!ok) {
        return false;
    }
    *user_ns = FiletimeValue(user) * 100;
    *kernel_ns = FiletimeValue(kernel) * 100;
    return true;
}

// errno value, 0 on success.
s32 ReadClock(s32 clock_id, Timespec* out) {
    if (out == nullptr) {
        return kEFAULT;
    }
    u64 user = 0, kernel = 0;
    switch (clock_id) {
    case 0:  // real time
    case 9:
    case 10:
    case 16: // Sony's network clocks: no network time here, the system clock stands in
    case 17:
    case 18:
    case 19:
        *out = FromNs(RealtimeNs());
        return 0;
    case 13: // real time, whole seconds
        *out = Timespec{static_cast<s64>(RealtimeNs() / 1'000'000'000ull), 0};
        return 0;
    case 4:  // monotonic and uptime families
    case 5:
    case 7:
    case 8:
    case 11:
    case 12:
        *out = FromNs(Sync::MonotonicNs());
        return 0;
    case 1: // user CPU time of the process
        if (!CpuTimes(false, &user, &kernel)) {
            return kEINVAL;
        }
        *out = FromNs(user);
        return 0;
    case 2:  // user + system CPU time of the process
    case 15:
        if (!CpuTimes(false, &user, &kernel)) {
            return kEINVAL;
        }
        *out = FromNs(user + kernel);
        return 0;
    case 14: // CPU time of the calling thread
        if (!CpuTimes(true, &user, &kernel)) {
            return kEINVAL;
        }
        *out = FromNs(user + kernel);
        return 0;
    default:
        LOG_WARN(kLog, "clock id %d is not known", clock_id);
        return kEINVAL;
    }
}

// Seconds to add to UTC for local time, split into the standard part and the daylight part.
void LocalOffsets(s64* standard_sec, s64* daylight_sec) {
    DYNAMIC_TIME_ZONE_INFORMATION info;
    const DWORD kind = GetDynamicTimeZoneInformation(&info);
    *standard_sec = -static_cast<s64>(info.Bias + info.StandardBias) * 60;
    *daylight_sec = kind == TIME_ZONE_ID_DAYLIGHT
                        ? -static_cast<s64>(info.DaylightBias - info.StandardBias) * 60
                        : 0;
}

// Ticks per second of the time-stamp counter, measured against the performance counter. The
// counter runs at a constant rate on every processor this program can run on.
u64 MeasureTscFrequency() {
    LARGE_INTEGER qpc_frequency, start, now;
    QueryPerformanceFrequency(&qpc_frequency);
    const HANDLE thread = GetCurrentThread();
    const int priority = GetThreadPriority(thread);
    SetThreadPriority(thread, THREAD_PRIORITY_TIME_CRITICAL);
    u64 best = 0;
    // Three short windows; the middle value guards against one of them being disturbed.
    u64 samples[3];
    for (u64& sample : samples) {
        QueryPerformanceCounter(&start);
        const u64 tsc_start = __rdtsc();
        do {
            QueryPerformanceCounter(&now);
        } while (now.QuadPart - start.QuadPart < qpc_frequency.QuadPart / 20); // 50 ms
        const u64 tsc_end = __rdtsc();
        const u64 qpc_ticks = static_cast<u64>(now.QuadPart - start.QuadPart);
        sample = static_cast<u64>(static_cast<double>(tsc_end - tsc_start) *
                                  static_cast<double>(qpc_frequency.QuadPart) /
                                  static_cast<double>(qpc_ticks));
    }
    SetThreadPriority(thread, priority);
    const u64 low = samples[0] < samples[1] ? samples[0] : samples[1];
    const u64 high = samples[0] < samples[1] ? samples[1] : samples[0];
    best = samples[2] < low ? low : (samples[2] > high ? high : samples[2]);
    LOG_INFO(kLog, "time-stamp counter: %llu Hz (samples %llu, %llu, %llu)", best, samples[0],
             samples[1], samples[2]);
    return best;
}

// PS4 sceKernelGetTscFrequency.
PS4_ABI u64 sceKernelGetTscFrequency() {
    static const u64 frequency = MeasureTscFrequency();
    return frequency;
}

// PS4 sceKernelClockGettime(clock id, out timespec).
PS4_ABI s32 sceKernelClockGettime(s32 clock_id, Timespec* out) {
    return Sync::Sce(ReadClock(clock_id, out));
}

// POSIX clock_gettime.
PS4_ABI s32 ClockGettime(s32 clock_id, Timespec* out) {
    const s32 error = ReadClock(clock_id, out);
    if (error != 0) {
        *GuestThread::Errno() = error;
        return -1;
    }
    return 0;
}

void FillTimeOfDay(Timeval* tv, Timezone* tz) {
    if (tv != nullptr) {
        const u64 us = RealtimeNs() / 1000;
        tv->tv_sec = static_cast<s64>(us / 1'000'000);
        tv->tv_usec = static_cast<s64>(us % 1'000'000);
    }
    if (tz != nullptr) {
        s64 standard, daylight;
        LocalOffsets(&standard, &daylight);
        tz->tz_minuteswest = static_cast<s32>(-standard / 60);
        tz->tz_dsttime = daylight != 0 ? 1 : 0;
    }
}

// PS4 sceKernelGettimeofday(out timeval).
PS4_ABI s32 sceKernelGettimeofday(Timeval* tv) {
    if (tv == nullptr) {
        return Sync::Sce(kEFAULT);
    }
    FillTimeOfDay(tv, nullptr);
    return 0;
}

// POSIX gettimeofday(out timeval, out timezone).
PS4_ABI s32 Gettimeofday(Timeval* tv, Timezone* tz) {
    FillTimeOfDay(tv, tz);
    return 0;
}

// PS4 sceKernelGetProcessTime: microseconds since the process started.
PS4_ABI u64 sceKernelGetProcessTime() {
    return ProcessTimeUs();
}

// PS4 sceKernelConvertUtcToLocaltime(utc, out local, out details, out daylight seconds).
PS4_ABI s32 sceKernelConvertUtcToLocaltime(s64 utc, s64* local, Timesec* details,
                                           u64* daylight_sec) {
    s64 standard, daylight;
    LocalOffsets(&standard, &daylight);
    if (local != nullptr) {
        *local = utc + standard + daylight;
    }
    if (details != nullptr) {
        details->t = utc;
        details->west_sec = static_cast<u32>(standard);
        details->dst_sec = static_cast<u32>(daylight);
    }
    if (daylight_sec != nullptr) {
        *daylight_sec = static_cast<u64>(daylight);
    }
    return 0;
}

// PS4 sceKernelConvertLocaltimeToUtc(local, unused, out utc, out timezone, out daylight seconds).
PS4_ABI s32 sceKernelConvertLocaltimeToUtc(s64 local, s64, s64* utc, Timezone* tz,
                                           s32* daylight_sec) {
    s64 standard, daylight;
    LocalOffsets(&standard, &daylight);
    if (utc != nullptr) {
        *utc = local - standard - daylight;
    }
    if (tz != nullptr) {
        tz->tz_minuteswest = static_cast<s32>(-standard / 60);
        tz->tz_dsttime = daylight != 0 ? 1 : 0;
    }
    if (daylight_sec != nullptr) {
        *daylight_sec = static_cast<s32>(daylight);
    }
    return 0;
}

// POSIX getrusage(who, out usage): CPU times are real, the other counters are zero.
PS4_ABI s32 Getrusage(s32 who, Rusage* usage) {
    if (usage == nullptr) {
        *GuestThread::Errno() = kEFAULT;
        return -1;
    }
    std::memset(usage, 0, sizeof(*usage));
    u64 user = 0, kernel = 0;
    CpuTimes(who == 1 /* RUSAGE_THREAD */, &user, &kernel);
    usage->ru_utime = Timeval{static_cast<s64>(user / 1'000'000'000ull),
                              static_cast<s64>(user % 1'000'000'000ull / 1000)};
    usage->ru_stime = Timeval{static_cast<s64>(kernel / 1'000'000'000ull),
                              static_cast<s64>(kernel % 1'000'000'000ull / 1000)};
    return 0;
}

HLE_FUNCTION("libkernel", "sceKernelGetTscFrequency", sceKernelGetTscFrequency);
HLE_FUNCTION("libkernel", "sceKernelClockGettime", sceKernelClockGettime);
HLE_FUNCTION("libkernel", "clock_gettime", ClockGettime);
HLE_FUNCTION("libScePosix", "clock_gettime", ClockGettime);
HLE_FUNCTION("libkernel", "sceKernelGettimeofday", sceKernelGettimeofday);
HLE_FUNCTION("libkernel", "gettimeofday", Gettimeofday);
HLE_FUNCTION("libScePosix", "gettimeofday", Gettimeofday);
HLE_FUNCTION("libkernel", "sceKernelGetProcessTime", sceKernelGetProcessTime);
HLE_FUNCTION("libkernel", "sceKernelConvertUtcToLocaltime", sceKernelConvertUtcToLocaltime);
HLE_FUNCTION("libkernel", "sceKernelConvertLocaltimeToUtc", sceKernelConvertLocaltimeToUtc);
HLE_FUNCTION("libkernel", "getrusage", Getrusage);

} // namespace

u64 ProcessTimeUs() { return (Sync::MonotonicNs() - g_process_start_ns) / 1000; }

u64 TscFrequency() { return sceKernelGetTscFrequency(); }

} // namespace Kernel::Time
