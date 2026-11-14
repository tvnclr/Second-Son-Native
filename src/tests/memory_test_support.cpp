// SPDX-License-Identifier: GPL-3.0-or-later
// Stand-ins for the core package in the memory package's test programs: a log that counts lines
// per level, an export registry that only remembers what was registered, and an errno cell.
#include "memory_test_support.h"

#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <vector>

#include "core/guest_thread.h"
#include "hle/hle.h"

namespace {

bool g_verbose = false;
u32 g_log_counts[5] = {};
int g_checks = 0;
int g_failures = 0;
const char* g_section = "";

std::vector<Hle::Export>& Exports() {
    static std::vector<Hle::Export> exports; // built on first use: Register runs before main()
    return exports;
}

} // namespace

namespace Log {

void Init(const wchar_t*, Level) {}
void SetLevel(Level) {}
bool Enabled(Level) {
    return true; // so the Trace / Debug paths of the code under test run too
}
void Write(Level level, const char* channel, const char* fmt, ...) {
    ++g_log_counts[static_cast<u8>(level)];
    if (!g_verbose) {
        return;
    }
    static const char* const kNames[] = {"trace", "debug", "info", "warn", "error"};
    std::printf("      [%s %s] ", kNames[static_cast<u8>(level)], channel);
    va_list args;
    va_start(args, fmt);
    std::vprintf(fmt, args);
    va_end(args);
    std::printf("\n");
}
void Flush() {}

} // namespace Log

namespace Hle {

void Register(const Export& e) {
    Exports().push_back(e);
}

} // namespace Hle

namespace GuestThread {

s32* Errno() {
    return &TestSupport::Errno();
}

} // namespace GuestThread

namespace TestSupport {

void* FindExport(const char* library, const char* name) {
    for (const Hle::Export& e : Exports()) {
        if (std::strcmp(e.library, library) == 0 && std::strcmp(e.name, name) == 0) {
            return e.address;
        }
    }
    return nullptr;
}

u32 ExportCount() {
    return static_cast<u32>(Exports().size());
}

u32 LogCount(Log::Level level) {
    return g_log_counts[static_cast<u8>(level)];
}

void SetVerbose(bool verbose) {
    g_verbose = verbose;
}

s32& Errno() {
    static thread_local s32 cell = 0;
    return cell;
}

void Section(const char* name) {
    g_section = name;
    std::printf("-- %s\n", name);
}

void Check(bool ok, const char* text, const char* file, int line) {
    ++g_checks;
    if (!ok) {
        ++g_failures;
        std::printf("   FAILED [%s] %s  (%s:%d)\n", g_section, text, file, line);
    }
}

void CheckEqual(u64 a, u64 b, const char* text_a, const char* text_b, const char* file, int line) {
    ++g_checks;
    if (a != b) {
        ++g_failures;
        std::printf("   FAILED [%s] %s == %s: 0x%llx != 0x%llx  (%s:%d)\n", g_section, text_a, text_b, a, b,
                    file, line);
    }
}

int Finish() {
    std::printf("%d checks, %d failed\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}

} // namespace TestSupport
