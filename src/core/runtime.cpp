// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/runtime.h"

#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <cstring>

#include <windows.h>

#include "base/log.h"
#include "core/addrspace.h"

#ifdef SSN_PGO_GENERATE
extern "C" int __llvm_profile_write_file(void); // LLVM's profiling runtime
#endif

namespace Runtime {

namespace {
// One text field of a PSF file (param.sfo): its header, then 16-byte entries (key offset, format,
// length, room, data offset) into the key and data tables.
std::string PsfField(const std::wstring& path, const char* key) {
    FILE* file = _wfopen(path.c_str(), L"rb");
    if (file == nullptr) {
        return "";
    }
    std::string data(64 * 1024, '\0');
    data.resize(std::fread(data.data(), 1, data.size(), file));
    std::fclose(file);
    const auto u32_at = [&](size_t at) {
        u32 v = 0;
        if (at + 4 <= data.size()) {
            std::memcpy(&v, data.data() + at, 4);
        }
        return v;
    };
    if (data.size() < 20 || data.compare(0, 4, std::string("\0PSF", 4)) != 0) {
        return "";
    }
    const u32 keys = u32_at(8), values = u32_at(12), count = u32_at(16);
    for (u32 i = 0; i < count && 20 + 16 * (i + 1) <= data.size(); ++i) {
        const size_t entry = 20 + 16 * i;
        const u32 key_at = keys + (u32_at(entry) & 0xFFFF), length = u32_at(entry + 4);
        const u32 value_at = values + u32_at(entry + 12);
        if (key_at < data.size() && std::strcmp(data.c_str() + key_at, key) == 0 &&
            value_at + length <= data.size()) {
            std::string value = data.substr(value_at, length);
            value.resize(std::strlen(value.c_str()));
            return value;
        }
    }
    return "";
}
} // namespace

const std::string& TitleId() {
    static const std::string id = [] {
        for (const std::wstring& dir : {Config::Get().game_patch_dir, Config::Get().game_base_dir}) {
            if (!dir.empty()) {
                if (std::string read = PsfField(dir + L"\\sce_sys\\param.sfo", "TITLE_ID"); read.size() == 9) {
                    return read;
                }
            }
        }
        return std::string("CUSA00004");
    }();
    return id;
}
namespace {

std::atomic<bool> g_shutting_down{false};
std::atomic<bool> g_first_submit_seen{false};

constexpr u32 kMaxReports = 16;
void (*g_reports[kMaxReports])() = {};
std::atomic<u32> g_report_count{0};
void (*g_stall_reports[kMaxReports])() = {}; // AddStallReport
std::atomic<u32> g_stall_report_count{0};

DWORD WINAPI WatchdogMain(void* parameter) {
    const u32 seconds = static_cast<u32>(reinterpret_cast<uintptr_t>(parameter));
    Sleep(seconds * 1000);
    LOG_WARN("runtime", "watchdog: %u seconds have passed; where every game thread is:", seconds);
    Crash::DumpGuestThreads();
    Shutdown(2, "watchdog after %u seconds", seconds);
}

// WatchProgress: once a second, the counter; when it stays the same `seconds` long, where every
// game thread is goes to the log, once, until it moves again.
struct ProgressWatch {
    u64 (*read)();
    u32 seconds;
    const char* what;
};
DWORD WINAPI ProgressMain(void* parameter) {
    const ProgressWatch watch = *static_cast<ProgressWatch*>(parameter);
    delete static_cast<ProgressWatch*>(parameter);
    u64 last = watch.read();
    u32 still = 0;
    bool told = false;
    for (;;) {
        Sleep(1000);
        const u64 now = watch.read();
        if (now != last) {
            if (told) {
                LOG_INFO("runtime", "%s again after %u s", watch.what, still);
            }
            last = now;
            still = 0;
            told = false;
            continue;
        }
        if (++still >= watch.seconds && !told && !g_shutting_down.load()) {
            told = true;
            LOG_WARN("runtime", "no %s for %u s (%llu so far); where every game thread is:", watch.what, still, now);
            Crash::DumpGuestThreads();
            const u32 reports = g_stall_report_count.load();
            for (u32 i = 0; i < reports && i < kMaxReports; ++i) {
                if (g_stall_reports[i] != nullptr) {
                    g_stall_reports[i]();
                }
            }
        }
    }
}

} // namespace

void WatchProgress(u64 (*read)(), u32 seconds, const char* what) {
    const HANDLE thread = CreateThread(nullptr, 0, &ProgressMain, new ProgressWatch{read, seconds, what}, 0, nullptr);
    if (thread != nullptr) {
        SetThreadDescription(thread, L"progress watch");
        CloseHandle(thread);
    }
}

void Shutdown(int exit_code, const char* reason_fmt, ...) {
    // Game threads keep running while this happens, and several can end up here at once (a crash
    // on one thread while the watchdog fires): the first one does the work, the others wait for
    // the process to disappear.
    if (g_shutting_down.exchange(true)) {
        Sleep(INFINITE);
    }
    char reason[512];
    va_list args;
    va_start(args, reason_fmt);
    std::vsnprintf(reason, sizeof(reason), reason_fmt, args);
    va_end(args);

    if (exit_code == 0) {
        LOG_INFO("runtime", "shutting down: %s", reason);
    } else {
        LOG_ERROR("runtime", "shutting down (exit code %d): %s", exit_code, reason);
    }
    const u32 reports = g_report_count.load();
    for (u32 i = 0; i < reports && i < kMaxReports; ++i) {
        if (g_reports[i] != nullptr) {
            g_reports[i]();
        }
    }
    Thunks::LogSummary();
    const AddrSpace::Stats stats = AddrSpace::GetStats();
    LOG_INFO("runtime", "memory given to the game: %llu MiB committed (limit %llu MiB)",
             stats.committed >> 20, stats.commit_limit >> 20);
    Log::Flush();
#ifdef SSN_PGO_GENERATE
    // A profile-generating build (-fprofile-instr-generate -DSSN_PGO_GENERATE): write the counts now,
    // TerminateProcess skips the runtime's own write at exit.
    __llvm_profile_write_file();
#endif
    // No destructors: game threads are alive and would run into torn-down state.
    TerminateProcess(GetCurrentProcess(), static_cast<UINT>(exit_code));
    Sleep(INFINITE);
    __builtin_unreachable();
}

void AddStallReport(void (*report)()) {
    const u32 index = g_stall_report_count.fetch_add(1);
    if (index < kMaxReports) {
        g_stall_reports[index] = report;
    }
}

void AddShutdownReport(void (*report)()) {
    const u32 index = g_report_count.fetch_add(1);
    if (index < kMaxReports) {
        g_reports[index] = report;
    }
}

void OnFirstGpuSubmit(const char* function_name) {
    if (g_first_submit_seen.exchange(true)) {
        return;
    }
    LOG_INFO("runtime", "first GPU submit (%s)", function_name);
    Log::Flush();
    if (Config::Get().stop_at_first_gpu_submit) {
        Shutdown(0, "stopped at the first GPU submit, as asked");
    }
}

void StartWatchdog(u32 seconds) {
    if (seconds == 0) {
        return;
    }
    const HANDLE thread = CreateThread(
        nullptr, 0, &WatchdogMain, reinterpret_cast<void*>(static_cast<uintptr_t>(seconds)), 0,
        nullptr);
    if (thread == nullptr) {
        LOG_ERROR("runtime", "the watchdog thread could not be created (error %lu)",
                  GetLastError());
        return;
    }
    CloseHandle(thread);
}

} // namespace Runtime
