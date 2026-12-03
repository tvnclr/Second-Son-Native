// SPDX-License-Identifier: GPL-3.0-or-later
//
// Tests of the kernel-misc package (src/kernel/module.cpp, src/kernel/misc.cpp,
// src/libs/libcinternal.cpp, src/libs/sysmodule.cpp) without the game and without the rest of the
// program. The services of other packages those files call (log, export registry, module list,
// thread-local layout, guest threads, shutdown) are replaced by small stand-ins defined here, and
// every function is called the way the game calls it: through the address registered with Hle and
// with the PS4 calling convention.
//
//   powershell -NoProfile -File tools\check.ps1 -Exe out\kernel-misc\test.exe src\tests\misc_test.cpp
//       src\kernel\module.cpp src\kernel\misc.cpp src\libs\libcinternal.cpp src\libs\sysmodule.cpp
//   out\kernel-misc\test.exe

#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <set>
#include <string>
#include <vector>

#include "base/log.h"
#include "base/types.h"
#include "core/guest_thread.h"
#include "core/modules.h"
#include "core/runtime.h"
#include "core/tls.h"
#include "hle/hle.h"
#include "kernel/errors.h"

// ------------------------------------------------------------------------------------------------
// Stand-ins for other packages
// ------------------------------------------------------------------------------------------------

namespace {

struct LogLine {
    Log::Level level;
    std::string channel;
    std::string text;
};
std::vector<LogLine>& LogLines() {
    static std::vector<LogLine> lines;
    return lines;
}
bool g_echo_log = false;

std::vector<Hle::Export>& Exports() {
    static std::vector<Hle::Export> exports;
    return exports;
}
std::set<std::string>& ProvidedNids() {
    static std::set<std::string> nids;
    return nids;
}

std::vector<Modules::Module*> g_modules;
thread_local s32 t_errno = 0;

} // namespace

namespace Log {
bool Enabled(Level) {
    return true; // every level, so the formatting of trace and debug messages runs too
}
void Write(Level level, const char* channel, const char* fmt, ...) {
    char text[2048];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(text, sizeof(text), fmt, ap);
    va_end(ap);
    LogLines().push_back({level, channel, text});
    if (g_echo_log)
        std::printf("    [%s] %s\n", channel, text);
}
} // namespace Log

namespace Hle {
void Register(const Export& e) {
    Exports().push_back(e);
}
void* Find(std::string_view, std::string_view nid) {
    return ProvidedNids().count(std::string(nid)) != 0 ? reinterpret_cast<void*>(1) : nullptr;
}
} // namespace Hle

namespace Modules {
const std::vector<Module*>& All() {
    return g_modules;
}
Module* Main() {
    return g_modules.empty() ? nullptr : g_modules.front();
}
Module* ByAddress(u64 addr) {
    for (Module* m : g_modules) {
        if (addr >= m->base && addr < m->base + m->size)
            return m;
    }
    return nullptr;
}
std::string Describe(u64 addr) {
    char text[64];
    if (const Module* m = ByAddress(addr))
        std::snprintf(text, sizeof(text), "%s+0x%llx", m->name.c_str(), static_cast<unsigned long long>(addr - m->base));
    else
        std::snprintf(text, sizeof(text), "0x%llx", static_cast<unsigned long long>(addr));
    return text;
}
} // namespace Modules

namespace Tls {
u64 StaticOffset(u32 index) {
    return 0x100 * index;
}
} // namespace Tls

namespace GuestThread {
s32* Errno() {
    return &t_errno;
}
Thread* Current() {
    return nullptr;
}
const char* Name(const Thread*) {
    return "test";
}
} // namespace GuestThread

namespace Runtime {
void Shutdown(int exit_code, const char* reason_fmt, ...) {
    va_list ap;
    va_start(ap, reason_fmt);
    std::printf("UNEXPECTED Runtime::Shutdown(%d): ", exit_code);
    std::vprintf(reason_fmt, ap);
    std::printf("\n");
    va_end(ap);
    std::exit(90);
}
} // namespace Runtime

namespace Kernel {
u64* ApplicationHeapApi(); // defined in src/kernel/module.cpp, no header yet
}

// ------------------------------------------------------------------------------------------------
// Test plumbing
// ------------------------------------------------------------------------------------------------

namespace {

int g_checks = 0;
int g_failures = 0;

void Check(bool ok, const char* what, const char* file, int line) {
    ++g_checks;
    if (!ok) {
        ++g_failures;
        std::printf("FAIL %s:%d  %s\n", file, line, what);
    }
}
#define CHECK(cond) Check((cond), #cond, __FILE__, __LINE__)
#define CHECK_EQ(a, b)                                                                             \
    do {                                                                                           \
        const long long va_ = static_cast<long long>(a);                                           \
        const long long vb_ = static_cast<long long>(b);                                           \
        ++g_checks;                                                                                \
        if (va_ != vb_) {                                                                          \
            ++g_failures;                                                                          \
            std::printf("FAIL %s:%d  %s = %lld (0x%llx), expected %s = %lld (0x%llx)\n", __FILE__, \
                        __LINE__, #a, va_, va_, #b, vb_, vb_);                                     \
        }                                                                                          \
    } while (0)

const Hle::Export* FindExport(const char* library, const char* name) {
    for (const Hle::Export& e : Exports()) {
        if (std::strcmp(e.library, library) == 0 && std::strcmp(e.name, name) == 0)
            return &e;
    }
    return nullptr;
}

template <typename F>
F Function(const char* library, const char* name) {
    const Hle::Export* e = FindExport(library, name);
    if (e == nullptr || e->is_data) {
        std::printf("FATAL: function %s:%s is not registered\n", library, name);
        std::exit(91);
    }
    return reinterpret_cast<F>(e->address);
}

void* Object(const char* library, const char* name) {
    const Hle::Export* e = FindExport(library, name);
    if (e == nullptr || !e->is_data) {
        std::printf("FATAL: object %s:%s is not registered\n", library, name);
        std::exit(91);
    }
    return e->address;
}

int CountLog(const char* channel, Log::Level level) {
    int n = 0;
    for (const LogLine& l : LogLines())
        n += l.channel == channel && l.level == level;
    return n;
}

// ------------------------------------------------------------------------------------------------
// A System V va_list built by hand
// ------------------------------------------------------------------------------------------------

struct SysVVaList {
    u32 gp_offset;
    u32 fp_offset;
    u8* overflow_arg_area;
    u8* reg_save_area;
};

// Places arguments where a System V caller of a variadic function puts them: integers in the
// integer registers left over after the named parameters, doubles in xmm0..7, the rest on the
// stack in order.
class VaBuilder {
public:
    explicit VaBuilder(u32 named_integer_params) : gp_used_(named_integer_params) {
        std::memset(save_, 0xEE, sizeof(save_));
    }

    void Push(int v) { PushInt(0xDEADBEEF00000000ull | static_cast<u32>(v)); } // upper half is garbage
    void Push(unsigned v) { PushInt(0xDEADBEEF00000000ull | v); }
    void Push(long long v) { PushInt(static_cast<u64>(v)); }
    void Push(unsigned long long v) { PushInt(v); }
    void Push(const char* v) { PushInt(reinterpret_cast<u64>(v)); }
    void Push(const void* v) { PushInt(reinterpret_cast<u64>(v)); }
    void Push(int* v) { PushInt(reinterpret_cast<u64>(v)); }
    void Push(double v) {
        if (fp_used_ < 8) {
            std::memcpy(save_ + 48 + 16 * fp_used_++, &v, 8);
        } else {
            u64 raw;
            std::memcpy(&raw, &v, 8);
            stack_.push_back(raw);
        }
    }
    // An 80-bit long double, always on the stack, 16-byte aligned.
    void PushLongDouble(u64 mantissa, u16 sign_exponent) {
        if (stack_.size() % 2 != 0)
            stack_.push_back(0x5555555555555555ull);
        stack_.push_back(mantissa);
        stack_.push_back(sign_exponent | 0xAAAAAAAAAAAA0000ull);
    }

    SysVVaList* List() {
        stack_.push_back(0); // keeps data() valid for an empty list
        list_.gp_offset = named_ * 8;
        list_.fp_offset = 48;
        list_.overflow_arg_area = reinterpret_cast<u8*>(stack_.data());
        list_.reg_save_area = save_;
        return &list_;
    }
    void SetNamed(u32 n) { named_ = n; }

private:
    void PushInt(u64 v) {
        if (gp_used_ < 6)
            std::memcpy(save_ + 8 * gp_used_++, &v, 8);
        else
            stack_.push_back(v);
    }
    alignas(16) u8 save_[176];
    std::vector<u64> stack_;
    u32 gp_used_;
    u32 fp_used_ = 0;
    u32 named_ = 0;
    SysVVaList list_{};
};

using VsnprintfFn = PS4_ABI s32 (*)(char*, u64, const char*, SysVVaList*);
using VprintfFn = PS4_ABI s32 (*)(const char*, SysVVaList*);
using PrintfFn = PS4_ABI s32 (*)(const char*, ...);
using FflushFn = PS4_ABI s32 (*)(void*);

VsnprintfFn g_vsnprintf;

template <typename... A>
std::string Format(int* result, u64 size, const char* fmt, A... args) {
    // As if called from "void debug(const char* fmt, ...)": one named integer parameter.
    VaBuilder builder(1);
    builder.SetNamed(1);
    (builder.Push(args), ...);
    std::vector<char> buffer(size + 1, '#');
    *result = g_vsnprintf(buffer.data(), size, fmt, builder.List());
    return size != 0 ? std::string(buffer.data()) : std::string();
}

// Formats with the code under test and with the host's snprintf and compares text and length.
// `host_fmt` is the same specification spelled for the host (its long is 32 bits wide).
template <typename... A>
void Same(int line, const char* fmt, const char* host_fmt, A... args) {
    int mine_n = 0;
    const std::string mine = Format(&mine_n, 600, fmt, args...);
    char host[600];
    const int host_n = std::snprintf(host, sizeof(host), host_fmt, args...);
    ++g_checks;
    if (mine != host || mine_n != host_n) {
        ++g_failures;
        std::printf("FAIL line %d  format \"%s\": got \"%s\" (%d), host \"%s\" (%d)\n", line, fmt, mine.c_str(), mine_n,
                    host, host_n);
    }
}
#define SAME(fmt, ...) Same(__LINE__, fmt, fmt, __VA_ARGS__)
#define SAME_AS(fmt, host_fmt, ...) Same(__LINE__, fmt, host_fmt, __VA_ARGS__)

template <typename... A>
void Expect(int line, const char* expected, const char* fmt, A... args) {
    int n = 0;
    const std::string mine = Format(&n, 600, fmt, args...);
    ++g_checks;
    if (mine != expected || n != static_cast<int>(std::strlen(expected))) {
        ++g_failures;
        std::printf("FAIL line %d  format \"%s\": got \"%s\" (%d), expected \"%s\"\n", line, fmt, mine.c_str(), n, expected);
    }
}
#define EXPECT(expected, fmt, ...) Expect(__LINE__, expected, fmt, __VA_ARGS__)

void TestFormatter() {
    std::printf("formatter (vsnprintf against the host's snprintf)\n");
    g_vsnprintf = Function<VsnprintfFn>("libSceLibcInternal", "vsnprintf");

    // Integers: conversions, flags, width, precision.
    const int ints[] = {0, 1, -1, 7, -42, 255, 4096, 123456789, -123456789, 2147483647, -2147483647 - 1};
    const char* const int_formats[] = {"%d",   "%i",   "%5d",   "%-5d|", "%05d", "%+d",   "% d",   "%.3d",  "%8.3d",
                                       "%-8.3d|", "%+.0d", "%.0d", "%08.3d", "%+05d", "% 05d", "%u",    "%x",    "%X",
                                       "%o",   "%#x",  "%#X",   "%#o",   "%08x", "%#010x", "%-#10x|", "%.5x", "%#.5x",
                                       "%10u", "%-10u|", "%#.0x", "%#.0o", "%3d%%", "[%*d]", "%hhd",  "%hhu",  "%hd",
                                       "%hu",  "%hx",  "%hhx"};
    for (const char* f : int_formats) {
        for (int v : ints) {
            if (std::strchr(f, '*') != nullptr)
                Same(__LINE__, f, f, 6, v);
            else
                Same(__LINE__, f, f, v);
        }
    }
    SAME("[%*d] [%-*d] [%.*d] [%*.*d]", 6, 42, 6, 42, 4, 42, 8, 3, 42);
    // The shipped PS4 libc keeps field zero-padding with alternate octal.
    EXPECT("[00000]", "[%#05o]", 0u);
    EXPECT("[00010]", "[%#05o]", 8u);
    SAME("[%*d]", -6, 42);  // negative width from an argument: left-justified
    SAME("[%.*d]", -1, 42); // negative precision from an argument: as if not given

    // 64-bit integers. On the PS4 long is 64 bits; the host needs "ll" for the same value.
    const long long wide[] = {0, 1, -1, 4294967296ll, -4294967297ll, 9223372036854775807ll, -9223372036854775807ll - 1};
    for (long long v : wide) {
        SAME_AS("%ld", "%lld", v);
        SAME_AS("%lu", "%llu", v);
        SAME_AS("%lx", "%llx", v);
        SAME_AS("%lX", "%llX", v);
        SAME_AS("%20ld|", "%20lld|", v);
        SAME_AS("%-20ld|", "%-20lld|", v);
        SAME_AS("%020ld|", "%020lld|", v);
        SAME_AS("%+ld", "%+lld", v);
        SAME_AS("%#lx", "%#llx", v);
        SAME_AS("%lo", "%llo", v);
        SAME("%lld", v);
        SAME("%llu", v);
        SAME("%llx", v);
        SAME("%zu", static_cast<unsigned long long>(v));
        SAME("%zx", static_cast<unsigned long long>(v));
        SAME("%zd", v);
        SAME("%jd", v);
        SAME("%ju", static_cast<unsigned long long>(v));
        SAME("%td", v);
        SAME_AS("%qd", "%lld", v);
        SAME_AS("%.25ld", "%.25lld", v);
    }

    // Characters and strings.
    SAME("%c%c%c", 'a', 'b', 'c');
    SAME("[%5c] [%-5c]", 'x', 'y');
    SAME("%s", "hello");
    SAME("[%10s] [%-10s] [%.3s] [%10.3s] [%-10.3s] [%.0s]", "hello", "hello", "hello", "hello", "hello", "hello");
    SAME("[%.*s] [%*s]", 2, "hello", 8, "hi");
    SAME("%s and %s", "one", "two");
    SAME("%s", "");
    SAME("100%% %d%%", 50);
    EXPECT("(null)", "%s", static_cast<const char*>(nullptr));
    EXPECT("[    (null)]", "[%10s]", static_cast<const char*>(nullptr));
    EXPECT("[(nu]", "[%.3s]", static_cast<const char*>(nullptr));
    const u32 wide_text[] = {'w', 'i', 'd', 0xE9, 0};
    EXPECT("wid? [  wi]", "%ls [%4.2ls]", static_cast<const void*>(wide_text), static_cast<const void*>(wide_text));
    EXPECT("A?", "%lc%lc", 'A', 0x3042);

    // Pointers: 0x and lower-case hexadecimal.
    EXPECT("0x8001eff00", "%p", static_cast<const void*>(reinterpret_cast<void*>(0x8001eff00ull)));
    EXPECT("0x0", "%p", static_cast<const void*>(nullptr));
    EXPECT("[        0x1234]", "[%14p]", static_cast<const void*>(reinterpret_cast<void*>(0x1234ull)));

    // Floating point, through the host with the value taken as a double.
    const double doubles[] = {0.0, 1.0, -1.0, 0.5, 3.14159265358979, -2.5e-7, 1e10, 123456789.125, 1e300, -1e-300, 0.1, 99.9995};
    const char* const double_formats[] = {"%f",  "%.2f", "%10.3f|", "%-10.3f|", "%010.3f", "%+f", "% f",  "%.0f", "%#.0f",
                                          "%e",  "%.3e", "%E",      "%g",       "%.3g",    "%G",  "%#g",  "%15g|", "%-15g|",
                                          "%a",  "%.10g", "%12.4e|"};
    for (const char* f : double_formats) {
        for (double v : doubles)
            Same(__LINE__, f, f, v);
    }
    SAME("%.*f [%*.*f]", 3, 2.0 / 3.0, 12, 4, 1234.56789);

    // More arguments than registers: integers 6.. and doubles 9.. come from the stack.
    SAME("%d %d %d %d %d %d %d %d %d %d", 1, 2, 3, 4, 5, 6, 7, 8, 9, 10);
    SAME("%.1f %.1f %.1f %.1f %.1f %.1f %.1f %.1f %.1f %.1f %.1f", 1.0, 2.0, 3.0, 4.0, 5.0, 6.0, 7.0, 8.0, 9.0, 10.0, 11.0);
    SAME("%d %.2f %s %d %.2f %s %d %.2f %s %d %.2f %s %d %.2f %s %d %.2f %s %d %.2f %s %d %.2f %s %d %.2f %s %d %.2f %s", 1,
         1.5, "a", 2, 2.5, "b", 3, 3.5, "c", 4, 4.5, "d", 5, 5.5, "e", 6, 6.5, "f", 7, 7.5, "g", 8, 8.5, "h", 9, 9.5, "i", 10,
         10.5, "j");
    SAME_AS("%s: %lu bytes at %#lx (%d%%), %zu left, %5.1f ms", "%s: %llu bytes at %#llx (%d%%), %zu left, %5.1f ms", "read",
            123456789012ull, 0x10ffff0000ull, 42, 987654321ull, 16.67);

    // long double: 80-bit value on the stack. 1.5 = mantissa 0xC000000000000000, exponent 16383.
    {
        VaBuilder builder(1);
        builder.SetNamed(1);
        builder.Push(7);
        builder.PushLongDouble(0xC000000000000000ull, 16383);
        builder.Push(8); // goes to a register: the long double did not use one
        builder.PushLongDouble(0xA000000000000000ull, 0x8000 | (16383 + 3)); // -10.0
        char text[64];
        const int n = g_vsnprintf(text, sizeof(text), "%d %Lf %d %.1Lf", builder.List());
        CHECK(std::strcmp(text, "7 1.500000 8 -10.0") == 0);
        CHECK_EQ(n, 18);
    }

    // %n stores the count so far.
    {
        int count = -1;
        int n = 0;
        const std::string s = Format(&n, 64, "abc%d%n-", 12, &count);
        CHECK(s == "abc12-");
        CHECK_EQ(count, 5);
    }

    // Unknown conversion: shown as written, reported once.
    {
        const int warnings = CountLog("libc.internal", Log::Level::Warn);
        EXPECT("a %y b 5", "a %y b %d", 5);
        CHECK_EQ(CountLog("libc.internal", Log::Level::Warn), warnings + 1);
    }
    EXPECT("50%", "50%", 0); // format ending inside a specification

    // Truncation: the buffer gets size - 1 characters, the result is the full length.
    {
        int n = 0;
        std::string s = Format(&n, 6, "%s-%d", "abcdef", 12345);
        CHECK(s == "abcde");
        CHECK_EQ(n, 12);
        s = Format(&n, 1, "%d", 77);
        CHECK(s.empty());
        CHECK_EQ(n, 2);
        VaBuilder builder(1);
        builder.SetNamed(1);
        builder.Push(77);
        CHECK_EQ(g_vsnprintf(nullptr, 0, "%d!", builder.List()), 3); // length query
        char untouched[4] = {'x', 'y', 'z', 0};
        VaBuilder builder2(1);
        builder2.SetNamed(1);
        builder2.Push(77);
        CHECK_EQ(g_vsnprintf(untouched, 0, "%d!", builder2.List()), 3);
        CHECK(untouched[0] == 'x');
    }
}

std::vector<std::string> GameLines(size_t from) {
    std::vector<std::string> out;
    for (size_t i = from; i < LogLines().size(); ++i) {
        if (LogLines()[i].channel == "game.printf")
            out.push_back(LogLines()[i].text);
    }
    return out;
}

void TestPrintf() {
    std::printf("printf / vprintf / fflush (real System V variadic calls)\n");
    const auto ps4_printf = Function<PrintfFn>("libSceLibcInternal", "printf");
    const auto ps4_vprintf = Function<VprintfFn>("libSceLibcInternal", "vprintf");
    const auto ps4_fflush = Function<FflushFn>("libSceLibcInternal", "fflush");
    void* ps4_stdout = Object("libSceLibcInternal", "_Stdout");

    size_t mark = LogLines().size();
    int n = ps4_printf("plain line\n");
    CHECK_EQ(n, 11);
    n = ps4_printf("%s=%d %s=%#llx\n", "five", 5, "big", 0x123456789abcull);
    CHECK_EQ(n, 26);
    // Five integer registers, eight xmm registers, then the stack for both kinds.
    n = ps4_printf("%d %d %d %d %d %d %d %d | %.1f %.1f %.1f %.1f %.1f %.1f %.1f %.1f %.1f %.1f | %s %lld\n", 1, 2, 3, 4, 5, 6,
                   7, 8, 0.5, 1.5, 2.5, 3.5, 4.5, 5.5, 6.5, 7.5, 8.5, 9.5, "tail", -99ll);
    auto lines = GameLines(mark);
    CHECK_EQ(lines.size(), 3);
    if (lines.size() == 3) {
        CHECK(lines[0] == "plain line");
        CHECK(lines[1] == "five=5 big=0x123456789abc");
        CHECK(lines[2] == "1 2 3 4 5 6 7 8 | 0.5 1.5 2.5 3.5 4.5 5.5 6.5 7.5 8.5 9.5 | tail -99");
        if (lines[2] != "1 2 3 4 5 6 7 8 | 0.5 1.5 2.5 3.5 4.5 5.5 6.5 7.5 8.5 9.5 | tail -99")
            std::printf("    got: %s\n", lines[2].c_str());
    }
    CHECK_EQ(n, 69);

    // One log line per text line; a partial line waits for its end or for fflush.
    mark = LogLines().size();
    ps4_printf("first\nsecond\nthi");
    CHECK_EQ(GameLines(mark).size(), 2);
    ps4_printf("rd %d\n\nfifth", 3);
    lines = GameLines(mark);
    CHECK_EQ(lines.size(), 4);
    if (lines.size() == 4) {
        CHECK(lines[2] == "third 3");
        CHECK(lines[3].empty());
    }
    CHECK_EQ(ps4_fflush(ps4_stdout), 0);
    lines = GameLines(mark);
    CHECK_EQ(lines.size(), 5);
    if (lines.size() == 5)
        CHECK(lines[4] == "fifth");
    CHECK_EQ(ps4_fflush(nullptr), 0); // nothing pending: no extra line
    CHECK_EQ(GameLines(mark).size(), 5);

    // A line longer than the line buffer is split, nothing is lost.
    mark = LogLines().size();
    std::string long_text(2500, 'x');
    ps4_printf("%s\n", long_text.c_str());
    lines = GameLines(mark);
    size_t total = 0;
    for (const std::string& l : lines)
        total += l.size();
    CHECK(lines.size() >= 3);
    CHECK_EQ(total, 2500);

    // vprintf with a hand-built list.
    mark = LogLines().size();
    VaBuilder builder(1);
    builder.SetNamed(1);
    builder.Push("v");
    builder.Push(3);
    builder.Push(2.25);
    CHECK_EQ(ps4_vprintf("%s%d %.2f\n", builder.List()), 8);
    lines = GameLines(mark);
    CHECK_EQ(lines.size(), 1);
    if (!lines.empty())
        CHECK(lines[0] == "v3 2.25");
}

// ------------------------------------------------------------------------------------------------
// Module descriptions
// ------------------------------------------------------------------------------------------------

struct ModuleSegmentInfo {
    u64 address;
    u32 size;
    s32 prot;
};
struct ModuleInfoEx {
    u64 st_size;
    char name[256];
    s32 id;
    u32 tls_index;
    u64 tls_init_addr;
    u32 tls_init_size;
    u32 tls_size;
    u32 tls_offset;
    u32 tls_align;
    u64 init_proc_addr;
    u64 fini_proc_addr;
    u64 reserved1;
    u64 reserved2;
    u64 eh_frame_hdr_addr;
    u64 eh_frame_addr;
    u32 eh_frame_hdr_size;
    u32 eh_frame_size;
    ModuleSegmentInfo segments[4];
    u32 segment_count;
    u32 padding;
};
struct ModuleInfoForUnwind {
    u64 st_size;
    char name[256];
    u64 eh_frame_hdr_addr;
    u64 eh_frame_addr;
    u64 eh_frame_size;
    u64 seg0_addr;
    u64 seg0_size;
};
struct ProcParamHead {
    u64 size;
    u32 magic;
    u32 entry_count;
    u64 sdk_version;
};

template <typename T>
void Store(u8* at, T value) {
    std::memcpy(at, &value, sizeof(T));
}

// Writes a tiny .eh_frame at `frame` (two records and the terminator) and returns its length.
u64 WriteEhFrame(u8* frame) {
    Store<u32>(frame, 0x14); // a record of 0x14 bytes after the length
    std::memset(frame + 4, 0x11, 0x14);
    Store<u32>(frame + 0x18, 0x1C);
    std::memset(frame + 0x1C, 0x22, 0x1C);
    Store<u32>(frame + 0x38, 0); // terminator
    return 0x3C;
}

void TestModules() {
    std::printf("module descriptions\n");
    using FromAddrFn = PS4_ABI s32 (*)(u64, s32, ModuleInfoEx*);
    using ForUnwindFn = PS4_ABI s32 (*)(u64, s32, ModuleInfoForUnwind*);
    using MatchFn = PS4_ABI s32 (*)(const ModuleInfoEx*, u64);
    using ProcParamFn = PS4_ABI void* (*)();
    using SegInfoFn = PS4_ABI s32 (*)(u64*);
    using HeapApiFn = PS4_ABI void (*)(u64*);
    const auto from_addr = Function<FromAddrFn>("libkernel", "sceKernelGetModuleInfoFromAddr");
    const auto for_unwind = Function<ForUnwindFn>("libkernel", "sceKernelGetModuleInfoForUnwind");
    const auto match = Function<MatchFn>("libkernel", "__elf_phdr_match_addr");
    const auto proc_param = Function<ProcParamFn>("libkernel", "sceKernelGetProcParam");
    const auto seg_info = Function<SegInfoFn>("libkernel", "sceKernelInternalMemoryGetModuleSegmentInfo");
    const auto set_heap_api = Function<HeapApiFn>("libkernel", "_sceKernelRtldSetApplicationHeapAPI");

    CHECK(proc_param() == nullptr); // nothing loaded yet

    // Module 0, laid out like the game's files: code, read-only data, data; .eh_frame directly
    // before .eh_frame_hdr inside the code segment; fields absolute as the linker stores them.
    static u8 image0[0x10000];
    static u8 image1[0x10000];
    const u64 base0 = reinterpret_cast<u64>(image0);
    const u64 base1 = reinterpret_cast<u64>(image1);

    static Modules::Module exe;
    exe.name = "eboot.bin";
    exe.handle = 0;
    exe.base = base0;
    exe.size = sizeof(image0);
    exe.init = base0 + 0x40;
    exe.fini = base0 + 0x80;
    exe.tls_index = 1;
    exe.image.segments = {
        {Loader::kPtLoad, Loader::kPfRead | Loader::kPfExec, 0x0, 0x5F00, 0x5F00, 0x4000, 0},
        {Loader::kPtSceRelro, Loader::kPfRead, 0x8000, 0x1000, 0x1000, 0x4000, 0},
        {Loader::kPtLoad, Loader::kPfRead | Loader::kPfWrite, 0xC000, 0x3100, 0x800, 0x4000, 0},
    };
    exe.image.tls = {true, 0xC100, 4, 0x30, 8};
    const u64 frame_len = WriteEhFrame(image0 + 0x4100 - 0x3C);
    const u64 hdr0 = base0 + 0x4100;
    image0[0x4100] = 1;    // version
    image0[0x4101] = 0x1B; // pointer encoding: relative to the field, signed 4 bytes
    image0[0x4102] = 0x03;
    image0[0x4103] = 0x3B;
    Store<s32>(image0 + 0x4104, -static_cast<s32>(frame_len) - 4);
    exe.eh_frame_hdr = hdr0;
    exe.eh_frame_hdr_size = 0x24;
    exe.proc_param = base0 + 0xC000;
    exe.proc_param_size = 0x48;
    ProcParamHead head{0x48, 0x4942524F, 2, 0x04008061};
    std::memcpy(image0 + 0xC000, &head, sizeof(head));

    // Module 1: fields left relative to the module, .eh_frame after its header (so its length has
    // to be measured), pointer stored as an absolute 8-byte address.
    static Modules::Module lib;
    lib.name = "libc.prx";
    lib.handle = 1;
    lib.base = base1;
    lib.size = sizeof(image1);
    lib.image.segments = {
        {Loader::kPtLoad, Loader::kPfRead | Loader::kPfExec, 0x0, 0x8000, 0x8000, 0x4000, 0},
        {Loader::kPtLoad, Loader::kPfRead | Loader::kPfWrite, 0x8000, 0x4000, 0x100, 0x4000, 0},
    };
    image1[0x2000] = 1;
    image1[0x2001] = 0x00; // absolute pointer
    image1[0x2002] = 0x03;
    image1[0x2003] = 0x3B;
    Store<u64>(image1 + 0x2004, base1 + 0x2040);
    const u64 frame_len1 = WriteEhFrame(image1 + 0x2040);
    lib.eh_frame_hdr = 0; // not filled by the linker: taken from the image
    lib.image.eh_frame_hdr = 0x2000;
    lib.image.eh_frame_hdr_size = 0x20;

    g_modules = {&exe, &lib};

    // sceKernelGetProcParam
    CHECK(proc_param() == image0 + 0xC000);

    // sceKernelGetModuleInfoFromAddr, called like libc.prx does: buffer not initialised, flags 2.
    ModuleInfoEx info;
    std::memset(&info, 0xCC, sizeof(info));
    CHECK_EQ(sizeof(info), 0x1A8);
    CHECK_EQ(from_addr(base0 + 0x1234, 2, &info), 0);
    CHECK_EQ(info.st_size, 0x1A8);
    CHECK(std::strcmp(info.name, "eboot.bin") == 0);
    CHECK_EQ(info.id, 0);
    CHECK_EQ(info.tls_index, 1);
    CHECK_EQ(info.tls_init_addr, base0 + 0xC100);
    CHECK_EQ(info.tls_init_size, 4);
    CHECK_EQ(info.tls_size, 0x30);
    CHECK_EQ(info.tls_offset, 0x100);
    CHECK_EQ(info.tls_align, 8);
    CHECK_EQ(info.init_proc_addr, base0 + 0x40);
    CHECK_EQ(info.fini_proc_addr, base0 + 0x80);
    CHECK_EQ(info.eh_frame_hdr_addr, hdr0);
    CHECK_EQ(info.eh_frame_hdr_size, 0x24);
    CHECK_EQ(info.eh_frame_addr, hdr0 - frame_len);
    CHECK_EQ(info.eh_frame_size, frame_len);
    CHECK_EQ(info.segment_count, 3);
    CHECK_EQ(info.segments[0].address, base0);
    CHECK_EQ(info.segments[0].size, 0x8000); // 0x5F00 in whole 16 KiB pages
    CHECK_EQ(info.segments[0].prot, 5);
    CHECK_EQ(info.segments[1].address, base0 + 0x8000);
    CHECK_EQ(info.segments[1].size, 0x4000);
    CHECK_EQ(info.segments[1].prot, 1);
    CHECK_EQ(info.segments[2].address, base0 + 0xC000);
    CHECK_EQ(info.segments[2].size, 0x4000);
    CHECK_EQ(info.segments[2].prot, 3);
    CHECK_EQ(info.segments[3].address, 0);

    // __elf_phdr_match_addr on that description: only the executable segment matches.
    CHECK_EQ(match(&info, base0), 1);
    CHECK_EQ(match(&info, base0 + 0x7FFF), 1);
    CHECK_EQ(match(&info, base0 + 0x8000), 0); // read-only data
    CHECK_EQ(match(&info, base0 + 0xC010), 0); // data
    CHECK_EQ(match(&info, base0 - 1), 0);
    CHECK_EQ(match(&info, base1 + 0x10), 0); // another module's code
    CHECK_EQ(match(nullptr, base0), 0);

    // Error paths.
    CHECK_EQ(from_addr(0x1000, 2, &info), Kernel::SceError(Kernel::kESRCH));
    CHECK_EQ(from_addr(base0, 3, &info), Kernel::SceError(Kernel::kEINVAL));
    CHECK_EQ(from_addr(base0, 0, nullptr), Kernel::SceError(Kernel::kEFAULT));

    // The second module: relative fields and a measured .eh_frame.
    CHECK_EQ(from_addr(base1 + 0x9000, 0, &info), 0);
    CHECK(std::strcmp(info.name, "libc.prx") == 0);
    CHECK_EQ(info.id, 1);
    CHECK_EQ(info.tls_index, 0);
    CHECK_EQ(info.tls_init_addr, 0);
    CHECK_EQ(info.init_proc_addr, 0);
    CHECK_EQ(info.eh_frame_hdr_addr, base1 + 0x2000);
    CHECK_EQ(info.eh_frame_hdr_size, 0x20);
    CHECK_EQ(info.eh_frame_addr, base1 + 0x2040);
    CHECK_EQ(info.eh_frame_size, frame_len1);
    CHECK_EQ(info.segment_count, 2);

    // sceKernelGetModuleInfoForUnwind, called like libc.prx does: st_size 0x130, flags 1.
    ModuleInfoForUnwind unwind;
    std::memset(&unwind, 0xCC, sizeof(unwind));
    unwind.st_size = 0x130;
    CHECK_EQ(sizeof(unwind), 0x130);
    CHECK_EQ(for_unwind(base0 + 0x5000, 1, &unwind), 0);
    CHECK_EQ(unwind.st_size, 0x130);
    CHECK(std::strcmp(unwind.name, "eboot.bin") == 0);
    CHECK_EQ(unwind.eh_frame_hdr_addr, hdr0);
    CHECK_EQ(unwind.eh_frame_addr, hdr0 - frame_len);
    CHECK_EQ(unwind.eh_frame_size, frame_len);
    CHECK_EQ(unwind.seg0_addr, base0);
    CHECK_EQ(unwind.seg0_size, 0x8000);
    // What libc.prx does next: the header must start with version 1 and lead to .eh_frame.
    CHECK_EQ(*reinterpret_cast<const u8*>(unwind.eh_frame_hdr_addr), 1);
    CHECK_EQ(*reinterpret_cast<const u32*>(unwind.eh_frame_addr), 0x14);

    unwind.st_size = 0x130;
    CHECK_EQ(for_unwind(base1 + 0x100, 1, &unwind), 0);
    CHECK(std::strcmp(unwind.name, "libc.prx") == 0);
    CHECK_EQ(unwind.eh_frame_addr, base1 + 0x2040);
    CHECK_EQ(unwind.eh_frame_size, frame_len1);
    CHECK_EQ(unwind.seg0_size, 0x8000);

    unwind.st_size = 0x100;
    CHECK_EQ(for_unwind(base0, 1, &unwind), Kernel::SceError(Kernel::kEINVAL));
    unwind.st_size = 0x130;
    CHECK_EQ(for_unwind(base0, 3, &unwind), Kernel::SceError(Kernel::kEINVAL));
    CHECK_EQ(for_unwind(0x2000, 1, &unwind), Kernel::SceError(Kernel::kESRCH));
    CHECK_EQ(for_unwind(base0, 1, nullptr), Kernel::SceError(Kernel::kEFAULT));

    // A header with a wrong version: reported, no .eh_frame.
    image1[0x2000] = 9;
    unwind.st_size = 0x130;
    CHECK_EQ(for_unwind(base1, 1, &unwind), 0);
    CHECK_EQ(unwind.eh_frame_addr, 0);
    CHECK_EQ(unwind.eh_frame_size, 0);
    image1[0x2000] = 1;

    // sceKernelInternalMemoryGetModuleSegmentInfo: success, nothing reported.
    u64 range[2] = {5, 6};
    CHECK_EQ(seg_info(range), 0);
    CHECK_EQ(range[0], 0);
    CHECK_EQ(range[1], 0);

    // _sceKernelRtldSetApplicationHeapAPI keeps the table.
    static u64 table[7] = {base1 + 0x10, base1 + 0x20, 0, 0, 0, 0, base1 + 0x30};
    CHECK(Kernel::ApplicationHeapApi() == nullptr);
    set_heap_api(table);
    CHECK(Kernel::ApplicationHeapApi() == table);
}

// ------------------------------------------------------------------------------------------------
// Time
// ------------------------------------------------------------------------------------------------

struct Ps4Tm {
    s32 tm_sec, tm_min, tm_hour, tm_mday, tm_mon, tm_year, tm_wday, tm_yday, tm_isdst;
};

bool SameFields(const Ps4Tm& a, const std::tm& b) {
    return a.tm_sec == b.tm_sec && a.tm_min == b.tm_min && a.tm_hour == b.tm_hour && a.tm_mday == b.tm_mday &&
           a.tm_mon == b.tm_mon && a.tm_year == b.tm_year && a.tm_wday == b.tm_wday && a.tm_yday == b.tm_yday &&
           a.tm_isdst == b.tm_isdst;
}

void TestTime() {
    std::printf("time conversions\n");
    using TimeFn = PS4_ABI s64 (*)(s64*);
    using GmtimeFn = PS4_ABI Ps4Tm* (*)(const s64*);
    using GmtimeSFn = PS4_ABI Ps4Tm* (*)(const s64*, Ps4Tm*);
    using MktimeFn = PS4_ABI s64 (*)(Ps4Tm*);
    const auto ps4_time = Function<TimeFn>("libSceLibcInternal", "time");
    const auto ps4_gmtime = Function<GmtimeFn>("libSceLibcInternal", "gmtime");
    const auto ps4_gmtime_s = Function<GmtimeSFn>("libSceLibcInternal", "gmtime_s");
    const auto ps4_localtime = Function<GmtimeFn>("libSceLibcInternal", "localtime");
    const auto ps4_mktime = Function<MktimeFn>("libSceLibcInternal", "mktime");

    CHECK_EQ(sizeof(Ps4Tm), 36);

    // time(): the host's clock, also stored through the pointer.
    s64 stored = 0;
    const s64 now = ps4_time(&stored);
    CHECK_EQ(now, stored);
    CHECK(now - static_cast<s64>(_time64(nullptr)) <= 1 && static_cast<s64>(_time64(nullptr)) - now <= 1);
    CHECK(ps4_time(nullptr) >= now);

    // Known dates.
    struct Known {
        s64 t;
        int year, mon, mday, hour, min, sec, wday, yday;
    };
    const Known known[] = {
        {0, 1970, 1, 1, 0, 0, 0, 4, 0},
        {-1, 1969, 12, 31, 23, 59, 59, 3, 364},
        {951782400, 2000, 2, 29, 0, 0, 0, 2, 59},
        {1700000000, 2023, 11, 14, 22, 13, 20, 2, 317},
        {4102444800, 2100, 1, 1, 0, 0, 0, 5, 0},
        {-2208988800, 1900, 1, 1, 0, 0, 0, 1, 0},
        {253402300799, 9999, 12, 31, 23, 59, 59, 5, 364},
        {1078099199, 2004, 2, 29, 23, 59, 59, 0, 59},
        {1104537600, 2005, 1, 1, 0, 0, 0, 6, 0},
    };
    for (const Known& k : known) {
        // The surrounding bytes prove that exactly 36 bytes are written.
        struct {
            u32 before;
            Ps4Tm tm;
            u32 after;
        } guarded;
        std::memset(&guarded, 0xAB, sizeof(guarded));
        Ps4Tm* r = ps4_gmtime_s(&k.t, &guarded.tm);
        CHECK(r == &guarded.tm);
        CHECK(guarded.before == 0xABABABAB && guarded.after == 0xABABABAB);
        const Ps4Tm& tm = guarded.tm;
        const bool ok = tm.tm_year == k.year - 1900 && tm.tm_mon == k.mon - 1 && tm.tm_mday == k.mday && tm.tm_hour == k.hour &&
                        tm.tm_min == k.min && tm.tm_sec == k.sec && tm.tm_wday == k.wday && tm.tm_yday == k.yday &&
                        tm.tm_isdst == 0;
        ++g_checks;
        if (!ok) {
            ++g_failures;
            std::printf("FAIL gmtime_s(%lld): %d-%02d-%02d %02d:%02d:%02d wday %d yday %d\n", static_cast<long long>(k.t),
                        tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday, tm.tm_hour, tm.tm_min, tm.tm_sec, tm.tm_wday, tm.tm_yday);
        }
    }

    // A sweep against the host's conversions (the host covers 1970 .. 3000).
    int mismatches_utc = 0, mismatches_local = 0, mismatches_mktime = 0, compared = 0;
    u64 seed = 0x243F6A8885A308D3ull;
    for (int i = 0; i < 200000; ++i) {
        seed = seed * 6364136223846793005ull + 1442695040888963407ull;
        const s64 t = i < 1000 ? static_cast<s64>(i) * 86400 * 31 + i : static_cast<s64>((seed >> 16) % 32503000000ull);
        const __time64_t host_t = t;
        std::tm host{};
        if (_gmtime64_s(&host, &host_t) != 0)
            continue;
        ++compared;
        const Ps4Tm* mine = ps4_gmtime(&t);
        if (mine == nullptr || !SameFields(*mine, host))
            ++mismatches_utc;
        if (i % 8 == 0 && _localtime64_s(&host, &host_t) == 0) {
            const Ps4Tm* local = ps4_localtime(&t);
            if (local == nullptr || !SameFields(*local, host))
                ++mismatches_local;
            if (local != nullptr) {
                Ps4Tm copy = *local;
                std::tm host_copy = host;
                const s64 back = ps4_mktime(&copy);
                const s64 host_back = static_cast<s64>(_mktime64(&host_copy));
                if (back != host_back || !SameFields(copy, host_copy))
                    ++mismatches_mktime;
            }
        }
    }
    CHECK(compared > 190000);
    CHECK_EQ(mismatches_utc, 0);
    CHECK_EQ(mismatches_local, 0);
    CHECK_EQ(mismatches_mktime, 0);

    // mktime inverts localtime (a time in January and one in July of 2014) and normalises fields.
    for (s64 t : {1389787200ll, 1405425600ll, 1700000000ll}) {
        Ps4Tm* local = ps4_localtime(&t);
        CHECK(local != nullptr);
        if (local != nullptr) {
            Ps4Tm copy = *local;
            CHECK_EQ(ps4_mktime(&copy), t);
        }
    }
    {
        Ps4Tm tm{};
        tm.tm_year = 114; // 2014
        tm.tm_mon = 12;   // one past December
        tm.tm_mday = 0;   // the day before the 1st
        tm.tm_hour = 12;
        tm.tm_isdst = -1;
        const s64 t = ps4_mktime(&tm);
        CHECK(t != -1);
        CHECK_EQ(tm.tm_year, 114);
        CHECK_EQ(tm.tm_mon, 11);
        CHECK_EQ(tm.tm_mday, 31);
        CHECK_EQ(tm.tm_wday, 3); // 31 December 2014 was a Wednesday
        CHECK_EQ(tm.tm_yday, 364);
    }
    // What Fios2 does to learn the time zone: mktime(localtime(t)) - mktime(gmtime(t)).
    {
        const s64 t = 1415923200;
        Ps4Tm a = *ps4_localtime(&t);
        const s64 local_seconds = ps4_mktime(&a);
        Ps4Tm b = *ps4_gmtime(&t);
        const s64 utc_as_local = ps4_mktime(&b);
        CHECK_EQ(local_seconds, t);
        CHECK(utc_as_local != -1);
        const s64 offset = local_seconds - utc_as_local;
        CHECK(offset > -15 * 3600 && offset < 15 * 3600 && offset % 900 == 0);
    }

    // Out of range and null arguments.
    Ps4Tm tm{};
    const s64 huge = 0x7FFFFFFFFFFFFFFFll;
    CHECK(ps4_gmtime_s(&huge, &tm) == nullptr);
    CHECK(ps4_gmtime(&huge) == nullptr);
    CHECK(ps4_gmtime_s(nullptr, &tm) == nullptr);
    const s64 zero = 0;
    CHECK(ps4_gmtime_s(&zero, nullptr) == nullptr);
    CHECK(ps4_gmtime(nullptr) == nullptr);
    CHECK(ps4_localtime(nullptr) == nullptr);
    CHECK_EQ(ps4_mktime(nullptr), -1);
    // Far past, still inside the calendar: year 1.
    const s64 year_one = -62135596800ll; // 0001-01-01 00:00:00
    CHECK(ps4_gmtime_s(&year_one, &tm) == &tm);
    CHECK_EQ(tm.tm_year, 1 - 1900);
    CHECK_EQ(tm.tm_yday, 0);
    CHECK_EQ(tm.tm_wday, 1); // a Monday in the proleptic Gregorian calendar
    const s64 before_year_one = year_one - 1;
    CHECK(ps4_gmtime_s(&before_year_one, &tm) == nullptr);
}

// ------------------------------------------------------------------------------------------------
// The rest of libkernel, libSceLibcInternal and libSceSysmodule
// ------------------------------------------------------------------------------------------------

void TestMisc() {
    std::printf("process services and signals\n");
    using IntFn = PS4_ABI s32 (*)();
    using SignalFn = PS4_ABI u64 (*)(s32, u64);
    using MaskFn = PS4_ABI s32 (*)(s32, const u32*, u32*);
    using FillFn = PS4_ABI s32 (*)(u32*);
    using PtrIntFn = PS4_ABI s32 (*)(u64);
    using RaiseFn = PS4_ABI s32 (*)(u32, s64);
    using TagFn = PS4_ABI void (*)(const char*);

    CHECK_EQ(Function<IntFn>("libkernel", "sceKernelIsNeoMode")(), 0);
    CHECK(*static_cast<u64*>(Object("libkernel", "__stack_chk_guard")) != 0);
    CHECK((*static_cast<u64*>(Object("libkernel", "__stack_chk_guard")) & 0xFF) == 0);
    CHECK(std::strcmp(*static_cast<const char**>(Object("libkernel", "__progname")), "eboot.bin") == 0);
    CHECK(FindExport("libkernel", "__stack_chk_fail") != nullptr);
    CHECK(FindExport("libkernel", "_exit") != nullptr);

    // A non-zero second argument is rejected and the call returns (zero would end the run).
    CHECK_EQ(Function<RaiseFn>("libkernel", "sceKernelDebugRaiseException")(0xA0020013, 1), Kernel::SceError(Kernel::kEINVAL));
    CHECK_EQ(Function<RaiseFn>("libkernel", "sceKernelDebugRaiseExceptionOnReleaseMode")(0xA0020001, 7),
             Kernel::SceError(Kernel::kEINVAL));
    Function<TagFn>("libkernel", "sceKernelPrintBacktraceWithModuleInfo")("SceLibc");
    Function<TagFn>("libkernel", "sceKernelPrintBacktraceWithModuleInfo")(nullptr);

    // signal: returns the previous handler.
    const auto ps4_signal = Function<SignalFn>("libkernel", "signal");
    CHECK_EQ(ps4_signal(9, 0), 0); // what libc.prx does: SIGKILL back to the default
    CHECK_EQ(ps4_signal(11, 0x800123450), 0);
    CHECK_EQ(ps4_signal(11, 1), 0x800123450);
    CHECK_EQ(ps4_signal(11, 0), 1);
    t_errno = 0;
    CHECK(ps4_signal(9, 0x800123450) == ~0ull); // SIGKILL cannot be caught
    CHECK_EQ(t_errno, Kernel::kEINVAL);
    CHECK(ps4_signal(17, 1) == ~0ull); // SIGSTOP cannot be ignored
    CHECK(ps4_signal(0, 0) == ~0ull);
    CHECK(ps4_signal(129, 0) == ~0ull);
    CHECK_EQ(ps4_signal(128, 5), 0);

    // sigfillset and the per-thread mask.
    const auto ps4_sigfillset = Function<FillFn>("libkernel", "sigfillset");
    const auto ps4_sigprocmask = Function<MaskFn>("libkernel", "sigprocmask");
    const auto ps4_sigprocmask2 = Function<MaskFn>("libkernel", "_sigprocmask");
    u32 all[4] = {};
    CHECK_EQ(ps4_sigfillset(all), 0);
    CHECK(all[0] == ~0u && all[1] == ~0u && all[2] == ~0u && all[3] == ~0u);
    CHECK_EQ(ps4_sigfillset(nullptr), -1);

    u32 old[4] = {1, 1, 1, 1};
    CHECK_EQ(ps4_sigprocmask(3, all, old), 0); // SIG_SETMASK, as libc.prx's locking code does
    CHECK(old[0] == 0 && old[1] == 0 && old[2] == 0 && old[3] == 0);
    u32 current[4] = {};
    CHECK_EQ(ps4_sigprocmask2(1, nullptr, current), 0); // setjmp: read the mask without changing it
    const u32 unblockable = (1u << 8) | (1u << 16);     // SIGKILL and SIGSTOP stay unblocked
    CHECK(current[0] == (~0u & ~unblockable) && current[1] == ~0u && current[3] == ~0u);
    CHECK_EQ(ps4_sigprocmask(3, old, nullptr), 0); // restore
    CHECK_EQ(ps4_sigprocmask(3, nullptr, current), 0);
    CHECK(current[0] == 0 && current[1] == 0);
    const u32 two[4] = {0x6, 0, 0, 0x80000000};
    const u32 one[4] = {0x2, 0, 0, 0};
    CHECK_EQ(ps4_sigprocmask(1, two, nullptr), 0); // SIG_BLOCK
    CHECK_EQ(ps4_sigprocmask(2, one, current), 0); // SIG_UNBLOCK, old value returned
    CHECK(current[0] == 0x6 && current[3] == 0x80000000);
    CHECK_EQ(ps4_sigprocmask2(3, current, old), 0); // longjmp: put a saved mask back
    CHECK(old[0] == 0x4 && old[3] == 0x80000000);
    t_errno = 0;
    CHECK_EQ(ps4_sigprocmask(9, one, nullptr), -1);
    CHECK_EQ(t_errno, Kernel::kEINVAL);
    CHECK_EQ(ps4_sigprocmask(9, nullptr, current), 0); // `how` only matters with a new set
    const u32 none[4] = {};
    ps4_sigprocmask(3, none, nullptr);

    CHECK_EQ(Function<PtrIntFn>("libkernel", "_is_signal_return")(0x800001000), 0);
    t_errno = 0;
    CHECK_EQ(Function<PtrIntFn>("libkernel", "sigreturn")(0x1234), -1);
    CHECK_EQ(t_errno, Kernel::kEINVAL);
}

void TestLibcRest() {
    std::printf("system C library: memory, heap trace info\n");
    using MallocFn = PS4_ABI void* (*)(u64);
    using FreeFn = PS4_ABI void (*)(void*);
    using MemcpyFn = PS4_ABI void* (*)(void*, const void*, u64);
    using MemsetFn = PS4_ABI void* (*)(void*, s32, u64);
    const auto ps4_malloc = Function<MallocFn>("libSceLibcInternal", "malloc");
    const auto ps4_free = Function<FreeFn>("libSceLibcInternal", "free");
    const auto ps4_memcpy = Function<MemcpyFn>("libSceLibcInternal", "memcpy");
    const auto ps4_memset = Function<MemsetFn>("libSceLibcInternal", "memset");

    u8* a = static_cast<u8*>(ps4_malloc(100));
    u8* b = static_cast<u8*>(ps4_malloc(0));
    CHECK(a != nullptr && b != nullptr && a != b);
    CHECK((reinterpret_cast<u64>(a) & 15) == 0);
    CHECK(reinterpret_cast<u64>(a) >> 40 == 0);
    CHECK(ps4_memset(a, 0x5A, 100) == a);
    CHECK(a[0] == 0x5A && a[99] == 0x5A);
    const char text[] = "copy me";
    CHECK(ps4_memcpy(a, text, sizeof(text)) == a);
    CHECK(std::strcmp(reinterpret_cast<char*>(a), "copy me") == 0);
    ps4_free(a);
    ps4_free(b);
    ps4_free(nullptr);

    Function<FreeFn>("libSceLibcInternal", "__cxa_finalize")(nullptr);
    CHECK(*static_cast<u64*>(Object("libSceLibcInternal", "Need_sceLibcInternal")) != 0);

    // sceLibcHeapGetTraceInfo with the block libc.prx passes.
    struct {
        u64 size;
        u32 flag;
        u32 get_segment_info;
        u64* mask;
        u64* table;
    } info = {0x20, 1, 0x77, nullptr, nullptr};
    using TraceFn = PS4_ABI void (*)(void*);
    Function<TraceFn>("libSceLibcInternalExt", "sceLibcHeapGetTraceInfo")(&info);
    CHECK_EQ(info.size, 0x20);
    CHECK_EQ(info.flag, 1);
    CHECK_EQ(info.get_segment_info, 0);
    CHECK(info.mask != nullptr && info.table != nullptr && info.mask != info.table);
    if (info.mask != nullptr && info.table != nullptr) {
        *info.mask = 0; // what libc.prx does with them
        info.table[0] = 0x1234;
        info.table[63] = 0x5678;
        CHECK(info.table[0] == 0x1234 && *info.mask == 0);
    }
    info.size = 8;
    info.mask = nullptr;
    Function<TraceFn>("libSceLibcInternalExt", "sceLibcHeapGetTraceInfo")(&info);
    CHECK(info.mask == nullptr); // too small a block is left alone
}

void TestSysmodule() {
    std::printf("sysmodule\n");
    using IdFn = PS4_ABI s32 (*)(u32);
    const auto load = Function<IdFn>("libSceSysmodule", "sceSysmoduleLoadModule");
    const auto unload = Function<IdFn>("libSceSysmodule", "sceSysmoduleUnloadModule");
    const s32 invalid = static_cast<s32>(0x805A1000);
    const s32 not_loaded = static_cast<s32>(0x805A1001);

    ProvidedNids() = {"lDqxaY1UbEo", "lbQKqsERhtE"}; // MsgDialog and DiscMap are "implemented"

    int infos = CountLog("sysmodule", Log::Level::Info);
    int warns = CountLog("sysmodule", Log::Level::Warn);
    CHECK_EQ(load(0xA4), 0);
    CHECK_EQ(CountLog("sysmodule", Log::Level::Info), infos + 1); // provided: Info, no warning
    CHECK_EQ(CountLog("sysmodule", Log::Level::Warn), warns);
    CHECK_EQ(load(0x8E), 0); // known but not implemented: success with a warning
    CHECK_EQ(CountLog("sysmodule", Log::Level::Warn), warns + 1);
    for (u32 id : {0x83u, 0xA0u, 0xACu, 0xADu, 0xB4u, 0xD7u}) // the other ids the game's files pass
        CHECK_EQ(load(id), 0);

    CHECK_EQ(load(0xA4), 0); // loaded twice, as the game does
    CHECK_EQ(unload(0xA4), 0);
    CHECK_EQ(unload(0xA4), 0);
    CHECK_EQ(unload(0xA4), not_loaded);
    CHECK_EQ(unload(0x8E), 0);
    CHECK_EQ(unload(0xD7), 0);
    CHECK_EQ(unload(0x84), not_loaded); // known, never loaded

    CHECK_EQ(load(0), invalid);
    CHECK_EQ(load(0x80000000), invalid);
    CHECK_EQ(load(0x7777), invalid);
    CHECK_EQ(unload(0), invalid);
    CHECK_EQ(unload(0x7777), invalid);
}

void TestRegistration() {
    std::printf("registered exports\n");
    struct Expected {
        const char* library;
        const char* name;
        bool is_data;
    };
    const Expected expected[] = {
        {"libkernel", "sceKernelGetProcParam", false},
        {"libkernel", "_sceKernelRtldSetApplicationHeapAPI", false},
        {"libkernel", "sceKernelGetModuleInfoFromAddr", false},
        {"libkernel", "sceKernelGetModuleInfoForUnwind", false},
        {"libkernel", "sceKernelInternalMemoryGetModuleSegmentInfo", false},
        {"libkernel", "__elf_phdr_match_addr", false},
        {"libkernel", "sceKernelIsNeoMode", false},
        {"libkernel", "__stack_chk_guard", true},
        {"libkernel", "__stack_chk_fail", false},
        {"libkernel", "__progname", true},
        {"libkernel", "_exit", false},
        {"libkernel", "sceKernelDebugRaiseException", false},
        {"libkernel", "sceKernelDebugRaiseExceptionOnReleaseMode", false},
        {"libkernel", "sceKernelPrintBacktraceWithModuleInfo", false},
        {"libkernel", "signal", false},
        {"libkernel", "sigprocmask", false},
        {"libkernel", "_sigprocmask", false},
        {"libkernel", "sigfillset", false},
        {"libkernel", "sigreturn", false},
        {"libkernel", "_is_signal_return", false},
        {"libSceLibcInternal", "malloc", false},
        {"libSceLibcInternal", "free", false},
        {"libSceLibcInternal", "memcpy", false},
        {"libSceLibcInternal", "memset", false},
        {"libSceLibcInternal", "printf", false},
        {"libSceLibcInternal", "vprintf", false},
        {"libSceLibcInternal", "vsnprintf", false},
        {"libSceLibcInternal", "fflush", false},
        {"libSceLibcInternal", "time", false},
        {"libSceLibcInternal", "gmtime", false},
        {"libSceLibcInternal", "gmtime_s", false},
        {"libSceLibcInternal", "localtime", false},
        {"libSceLibcInternal", "mktime", false},
        {"libSceLibcInternal", "__cxa_finalize", false},
        {"libSceLibcInternal", "_Stdout", true},
        {"libSceLibcInternal", "Need_sceLibcInternal", true},
        {"libSceLibcInternalExt", "sceLibcHeapGetTraceInfo", false},
        {"libSceSysmodule", "sceSysmoduleLoadModule", false},
        {"libSceSysmodule", "sceSysmoduleUnloadModule", false},
    };
    for (const Expected& e : expected) {
        const Hle::Export* found = FindExport(e.library, e.name);
        ++g_checks;
        if (found == nullptr || found->is_data != e.is_data || found->address == nullptr) {
            ++g_failures;
            std::printf("FAIL export %s:%s missing or of the wrong kind\n", e.library, e.name);
        }
    }
    CHECK_EQ(Exports().size(), sizeof(expected) / sizeof(expected[0]));
}

} // namespace

int main(int argc, char** argv) {
    g_echo_log = argc > 1 && std::strcmp(argv[1], "-v") == 0;
    TestRegistration();
    TestFormatter();
    TestPrintf();
    TestModules();
    TestTime();
    TestMisc();
    TestLibcRest();
    TestSysmodule();
    std::printf("%d checks, %d failed\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
