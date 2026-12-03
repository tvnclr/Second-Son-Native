// SPDX-License-Identifier: GPL-3.0-or-later
//
// libSceLibcInternal: the C library the PS4 system keeps for its own modules. The game's I/O
// library (libSceFios2.prx) imports a handful of C functions from it instead of from the C library
// the game ships (libc.prx), so those imports are system imports and are provided here:
//
//     malloc free memcpy memset printf vprintf vsnprintf fflush time gmtime gmtime_s localtime
//     mktime __cxa_finalize, the objects _Stdout and Need_sceLibcInternal,
//     and sceLibcHeapGetTraceInfo (library libSceLibcInternalExt, imported by the game's libc).
//
// Text formatting is written here from scratch, on purpose. The game calls printf with the System V
// variadic convention; clang refuses va_start inside a System V function when it targets Windows,
// so printf receives the argument registers as ordinary parameters and rebuilds the structure a
// System V va_list points to. vprintf and vsnprintf receive a pointer to that structure from the
// game. One formatter (FormatV) reads its arguments from it.
//
// Facts this file relies on, and where they were confirmed:
//   - struct tm is nine 32-bit integers (36 bytes): Fios2 copies exactly 0x24 bytes of it;
//     time_t is 64 bits: Fios2 stores the result of time() as a quadword.
//   - sceLibcHeapGetTraceInfo fills a 32-byte block {size, flag, flag2, pointer, pointer}: the
//     game's libc passes {0x20, 1, 0, 0, 0}, then writes through both pointers it gets back.

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <mutex>

#include "base/log.h"
#include "base/types.h"
#include "core/guest_thread.h"
#include "hle/hle.h"
#include "kernel/errors.h"

namespace {

// ------------------------------------------------------------------------------------------------
// System V AMD64 variable arguments
// ------------------------------------------------------------------------------------------------

// What a System V va_list is: an array of one of these, so a function taking a va_list receives a
// pointer to it. The register save area holds the six integer argument registers (8 bytes each)
// followed by xmm0..xmm7 (16 bytes each); arguments that did not fit in registers are read from
// the overflow area, 8 bytes each (16 for long double, 16-aligned).
struct SysVVaList {
    u32 gp_offset;         // offset of the next integer register inside reg_save_area; 48 = none left
    u32 fp_offset;         // offset of the next xmm register; 176 = none left
    u8* overflow_arg_area; // next argument passed on the stack
    u8* reg_save_area;
};
static_assert(sizeof(SysVVaList) == 24);
static_assert(offsetof(SysVVaList, overflow_arg_area) == 8);
static_assert(offsetof(SysVVaList, reg_save_area) == 16);

constexpr u32 kGpEnd = 6 * 8;
constexpr u32 kFpEnd = kGpEnd + 8 * 16;

class ArgReader {
public:
    explicit ArgReader(const SysVVaList& va) : va_(va) {}

    u64 Int() {
        u64 v;
        if (va_.gp_offset + 8 <= kGpEnd) {
            std::memcpy(&v, va_.reg_save_area + va_.gp_offset, 8);
            va_.gp_offset += 8;
        } else {
            std::memcpy(&v, va_.overflow_arg_area, 8);
            va_.overflow_arg_area += 8;
        }
        return v;
    }

    double Double() {
        double v;
        if (va_.fp_offset + 16 <= kFpEnd) {
            std::memcpy(&v, va_.reg_save_area + va_.fp_offset, 8);
            va_.fp_offset += 16;
        } else {
            std::memcpy(&v, va_.overflow_arg_area, 8);
            va_.overflow_arg_area += 8;
        }
        return v;
    }

    // long double is the 80-bit x87 format, always passed on the stack in a 16-byte slot. The host
    // has no such type, so the value is converted to double (enough for diagnostics).
    double LongDouble() {
        u8* p = reinterpret_cast<u8*>(AlignUp(reinterpret_cast<u64>(va_.overflow_arg_area), 16));
        u64 mantissa;
        u16 sign_exp;
        std::memcpy(&mantissa, p, 8);
        std::memcpy(&sign_exp, p + 8, 2);
        va_.overflow_arg_area = p + 16;

        const bool negative = (sign_exp & 0x8000) != 0;
        const int exponent = sign_exp & 0x7FFF;
        double v;
        if (exponent == 0x7FFF) {
            v = (mantissa << 1) == 0 ? HUGE_VAL : std::strtod("nan", nullptr);
        } else if (mantissa == 0) {
            v = 0.0;
        } else {
            // value = mantissa * 2^(exponent - 16383 - 63); denormals use exponent 1.
            v = std::ldexp(static_cast<double>(mantissa), (exponent == 0 ? 1 : exponent) - 16383 - 63);
        }
        return negative ? -v : v;
    }

private:
    SysVVaList va_;
};

// ------------------------------------------------------------------------------------------------
// Formatter
// ------------------------------------------------------------------------------------------------

// Where formatted characters go. `total` counts every character produced, stored or not.
struct Sink {
    virtual void Put(char c) = 0;
    u64 total = 0;

    void Write(const char* s, u64 n) {
        for (u64 i = 0; i < n; ++i)
            Put(s[i]);
    }
    void Fill(char c, s64 n) {
        for (s64 i = 0; i < n; ++i)
            Put(c);
    }

protected:
    ~Sink() = default;
};

// snprintf-style destination: keeps the first capacity - 1 characters.
struct BufferSink final : Sink {
    BufferSink(char* buffer, u64 capacity) : buffer_(buffer), capacity_(capacity) {}
    void Put(char c) override {
        if (total + 1 < capacity_)
            buffer_[total] = c;
        ++total;
    }
    void Terminate() {
        if (capacity_ != 0)
            buffer_[total < capacity_ ? total : capacity_ - 1] = '\0';
    }

private:
    char* buffer_;
    u64 capacity_;
};

enum class Length { None, Char, Short, Long, LongLong, Max, Size, Ptrdiff, LongDouble };

struct Spec {
    bool left = false;      // '-'
    bool plus = false;      // '+'
    bool space = false;     // ' '
    bool alternate = false; // '#'
    bool zero = false;      // '0'
    s64 width = 0;
    s64 precision = -1; // -1 = not given
    Length length = Length::None;
};

void WarnOnce(bool* flag, const char* what, const char* fmt) {
    if (*flag)
        return;
    *flag = true;
    LOG_WARN("libc.internal", "printf formatter: %s in format \"%s\" (reported once)", what, fmt);
}

// Sign-extends or truncates an integer argument according to its length modifier. The PS4 is
// LP64: long, long long, size_t, intmax_t and ptrdiff_t are all 64 bits.
s64 NarrowSigned(u64 raw, Length length) {
    switch (length) {
    case Length::Char:
        return static_cast<s8>(raw);
    case Length::Short:
        return static_cast<s16>(raw);
    case Length::None:
        return static_cast<s32>(raw);
    default:
        return static_cast<s64>(raw);
    }
}
u64 NarrowUnsigned(u64 raw, Length length) {
    switch (length) {
    case Length::Char:
        return static_cast<u8>(raw);
    case Length::Short:
        return static_cast<u16>(raw);
    case Length::None:
        return static_cast<u32>(raw);
    default:
        return raw;
    }
}

// Writes one converted integer: `prefix` is the sign or the "0x", `digits` the magnitude.
void EmitInteger(Sink& sink, const Spec& spec, const char* prefix, u64 prefix_len, const char* digits,
                 s64 digit_count) {
    // The precision is the minimum number of digits; with a precision the '0' flag is ignored.
    const s64 zeros_for_precision = spec.precision > digit_count ? spec.precision - digit_count : 0;
    const s64 body = static_cast<s64>(prefix_len) + zeros_for_precision + digit_count;
    const s64 pad = spec.width > body ? spec.width - body : 0;
    const bool zero_pad = spec.zero && !spec.left && spec.precision < 0;

    if (!spec.left && !zero_pad)
        sink.Fill(' ', pad);
    sink.Write(prefix, prefix_len);
    if (zero_pad)
        sink.Fill('0', pad);
    sink.Fill('0', zeros_for_precision);
    sink.Write(digits, static_cast<u64>(digit_count));
    if (spec.left)
        sink.Fill(' ', pad);
}

void FormatUnsigned(Sink& sink, const Spec& spec, u64 value, u32 base, bool upper, const char* sign) {
    char digits[24]; // 64 bits in octal need 22 digits plus a possible leading zero
    s64 count = 0;
    const char* alphabet = upper ? "0123456789ABCDEF" : "0123456789abcdef";
    for (u64 v = value; v != 0; v /= base)
        digits[sizeof(digits) - 1 - count++] = alphabet[v % base];
    // Alternate octal needs a leading zero, which an existing digit or precision may supply.
    const bool leading_octal_zero = spec.alternate && base == 8 && (count == 0 || spec.precision <= count);
    if (leading_octal_zero || (count == 0 && spec.precision != 0))
        digits[sizeof(digits) - 1 - count++] = '0';
    const char* first = digits + sizeof(digits) - count;

    char prefix[3] = {};
    u64 prefix_len = 0;
    if (sign[0] != '\0') {
        prefix[prefix_len++] = sign[0];
    } else if (spec.alternate && base == 16 && value != 0) {
        prefix[prefix_len++] = '0';
        prefix[prefix_len++] = upper ? 'X' : 'x';
    }
    EmitInteger(sink, spec, prefix, prefix_len, first, count);
}

void FormatSigned(Sink& sink, const Spec& spec, s64 value) {
    const char* sign = value < 0 ? "-" : spec.plus ? "+" : spec.space ? " " : "";
    const u64 magnitude = value < 0 ? 0 - static_cast<u64>(value) : static_cast<u64>(value);
    FormatUnsigned(sink, spec, magnitude, 10, false, sign);
}

void FormatText(Sink& sink, const Spec& spec, const char* text, u64 length) {
    const s64 pad = spec.width > static_cast<s64>(length) ? spec.width - static_cast<s64>(length) : 0;
    if (!spec.left)
        sink.Fill(' ', pad);
    sink.Write(text, length);
    if (spec.left)
        sink.Fill(' ', pad);
}

// Floating-point digits come from the host C library: the specification is rebuilt and handed to
// snprintf with the value as a double.
void FormatFloating(Sink& sink, const Spec& spec, char conversion, double value, const char* fmt) {
    char host_spec[48];
    int n = 0;
    host_spec[n++] = '%';
    if (spec.left)
        host_spec[n++] = '-';
    if (spec.plus)
        host_spec[n++] = '+';
    if (spec.space)
        host_spec[n++] = ' ';
    if (spec.alternate)
        host_spec[n++] = '#';
    if (spec.zero)
        host_spec[n++] = '0';
    // Width and precision are capped so the conversion fits the buffer below.
    const s64 width = spec.width > 400 ? 400 : spec.width;
    const s64 precision = spec.precision > 400 ? 400 : spec.precision;
    if (width > 0)
        n += std::snprintf(host_spec + n, sizeof(host_spec) - n, "%lld", static_cast<long long>(width));
    if (precision >= 0)
        n += std::snprintf(host_spec + n, sizeof(host_spec) - n, ".%lld", static_cast<long long>(precision));
    host_spec[n++] = conversion;
    host_spec[n] = '\0';

    char text[1024]; // the longest double with %f is 309 digits plus the capped precision
    const int written = std::snprintf(text, sizeof(text), host_spec, value);
    if (written < 0) {
        static bool warned = false;
        WarnOnce(&warned, "host could not convert a floating-point value", fmt);
        return;
    }
    static bool warned_cap = false;
    if (width != spec.width || precision != spec.precision || written >= static_cast<int>(sizeof(text)))
        WarnOnce(&warned_cap, "floating-point width or precision above 400 was reduced", fmt);
    sink.Write(text, static_cast<u64>(written) < sizeof(text) ? static_cast<u64>(written) : sizeof(text) - 1);
}

// Reads digits at *p as a non-negative number and advances *p.
s64 ParseNumber(const char** p) {
    s64 value = 0;
    while (**p >= '0' && **p <= '9') {
        if (value < 100000000)
            value = value * 10 + (**p - '0');
        ++*p;
    }
    return value;
}

// The formatter. Covers what a C runtime's own diagnostics use: flags - + space # 0, width and
// precision (numbers or *), length modifiers hh h l ll j z t L q, and the conversions
// d i u x X o p s c % n, f F e E g G a A (through the host, as doubles), ls / lc (wide text
// narrowed to ASCII). Anything else is copied to the output unchanged and reported once.
// Returns the number of characters produced.
u64 FormatV(Sink& sink, const char* fmt, const SysVVaList& va) {
    ArgReader args(va);
    const char* const whole_format = fmt;

    for (const char* p = fmt; *p != '\0';) {
        if (*p != '%') {
            sink.Put(*p++);
            continue;
        }
        const char* const start = p++;
        Spec spec;

        for (bool more = true; more;) {
            switch (*p) {
            case '-': spec.left = true; ++p; break;
            case '+': spec.plus = true; ++p; break;
            case ' ': spec.space = true; ++p; break;
            case '#': spec.alternate = true; ++p; break;
            case '0': spec.zero = true; ++p; break;
            default: more = false; break;
            }
        }

        if (*p == '*') {
            ++p;
            const s32 w = static_cast<s32>(args.Int());
            if (w < 0) { // a negative width means "left-justify"
                spec.left = true;
                spec.width = -static_cast<s64>(w);
            } else {
                spec.width = w;
            }
        } else {
            spec.width = ParseNumber(&p);
        }

        if (*p == '.') {
            ++p;
            if (*p == '*') {
                ++p;
                const s32 pr = static_cast<s32>(args.Int());
                spec.precision = pr < 0 ? -1 : pr; // a negative precision counts as not given
            } else {
                spec.precision = ParseNumber(&p);
            }
        }

        switch (*p) {
        case 'h':
            ++p;
            if (*p == 'h') {
                ++p;
                spec.length = Length::Char;
            } else {
                spec.length = Length::Short;
            }
            break;
        case 'l':
            ++p;
            if (*p == 'l') {
                ++p;
                spec.length = Length::LongLong;
            } else {
                spec.length = Length::Long;
            }
            break;
        case 'q': ++p; spec.length = Length::LongLong; break;
        case 'j': ++p; spec.length = Length::Max; break;
        case 'z': ++p; spec.length = Length::Size; break;
        case 't': ++p; spec.length = Length::Ptrdiff; break;
        case 'L': ++p; spec.length = Length::LongDouble; break;
        default: break;
        }

        const char conversion = *p;
        if (conversion == '\0') { // the format ends inside a specification: print what there is
            sink.Write(start, static_cast<u64>(p - start));
            break;
        }
        ++p;

        switch (conversion) {
        case '%':
            sink.Put('%');
            break;
        case 'd':
        case 'i':
            FormatSigned(sink, spec, NarrowSigned(args.Int(), spec.length));
            break;
        case 'u':
            FormatUnsigned(sink, spec, NarrowUnsigned(args.Int(), spec.length), 10, false, "");
            break;
        case 'x':
            FormatUnsigned(sink, spec, NarrowUnsigned(args.Int(), spec.length), 16, false, "");
            break;
        case 'X':
            FormatUnsigned(sink, spec, NarrowUnsigned(args.Int(), spec.length), 16, true, "");
            break;
        case 'o':
            FormatUnsigned(sink, spec, NarrowUnsigned(args.Int(), spec.length), 8, false, "");
            break;
        case 'p': {
            // Printed as 0x and the address in lower-case hexadecimal ("0x0" for a null pointer).
            Spec pointer_spec = spec;
            pointer_spec.alternate = false;
            const u64 value = args.Int();
            char digits[16];
            s64 count = 0;
            for (u64 v = value; v != 0; v >>= 4)
                digits[sizeof(digits) - 1 - count++] = "0123456789abcdef"[v & 15];
            if (count == 0)
                digits[sizeof(digits) - 1 - count++] = '0';
            EmitInteger(sink, pointer_spec, "0x", 2, digits + sizeof(digits) - count, count);
            break;
        }
        case 'c': {
            const u64 raw = args.Int();
            // %lc takes a 32-bit wide character; outside ASCII it is shown as '?'.
            char c = static_cast<char>(raw);
            if (spec.length == Length::Long && static_cast<u32>(raw) > 0x7F)
                c = '?';
            FormatText(sink, spec, &c, 1);
            break;
        }
        case 's': {
            const u64 raw = args.Int();
            if (raw == 0) {
                const u64 n = spec.precision >= 0 && spec.precision < 6 ? static_cast<u64>(spec.precision) : 6;
                FormatText(sink, spec, "(null)", n);
            } else if (spec.length == Length::Long) {
                // Wide text: wchar_t is 32 bits on the PS4. Narrowed one character at a time.
                const u32* wide = reinterpret_cast<const u32*>(raw);
                u64 n = 0;
                while ((spec.precision < 0 || n < static_cast<u64>(spec.precision)) && wide[n] != 0)
                    ++n;
                const s64 pad = spec.width > static_cast<s64>(n) ? spec.width - static_cast<s64>(n) : 0;
                if (!spec.left)
                    sink.Fill(' ', pad);
                for (u64 i = 0; i < n; ++i)
                    sink.Put(wide[i] <= 0x7F ? static_cast<char>(wide[i]) : '?');
                if (spec.left)
                    sink.Fill(' ', pad);
            } else {
                const char* text = reinterpret_cast<const char*>(raw);
                u64 n = 0;
                while ((spec.precision < 0 || n < static_cast<u64>(spec.precision)) && text[n] != '\0')
                    ++n;
                FormatText(sink, spec, text, n);
            }
            break;
        }
        case 'f':
        case 'F':
        case 'e':
        case 'E':
        case 'g':
        case 'G':
        case 'a':
        case 'A': {
            const double value = spec.length == Length::LongDouble ? args.LongDouble() : args.Double();
            FormatFloating(sink, spec, conversion, value, whole_format);
            break;
        }
        case 'n': {
            // Stores the number of characters produced so far through the pointer argument.
            const u64 raw = args.Int();
            if (raw == 0)
                break;
            switch (spec.length) {
            case Length::Char: *reinterpret_cast<s8*>(raw) = static_cast<s8>(sink.total); break;
            case Length::Short: *reinterpret_cast<s16*>(raw) = static_cast<s16>(sink.total); break;
            case Length::None: *reinterpret_cast<s32*>(raw) = static_cast<s32>(sink.total); break;
            default: *reinterpret_cast<s64*>(raw) = static_cast<s64>(sink.total); break;
            }
            break;
        }
        default: {
            // Unknown conversion: no argument is consumed, the text is shown as written.
            static bool warned = false;
            WarnOnce(&warned, "unsupported conversion", whole_format);
            sink.Write(start, static_cast<u64>(p - start));
            break;
        }
        }
    }
    return sink.total;
}

// ------------------------------------------------------------------------------------------------
// Standard output: one log line per text line
// ------------------------------------------------------------------------------------------------

// Text printed by the game is collected until a line is complete and then written to the log on
// channel "game.printf". A line that is not finished stays here until more text arrives or the
// game calls fflush. Lines longer than the buffer are split.
struct StdoutLines {
    std::mutex mutex;
    char line[1000];
    u64 used = 0;

    void EmitLocked() {
        line[used] = '\0';
        LOG_INFO("game.printf", "%s", line);
        used = 0;
    }
    void PutLocked(char c) {
        if (c == '\n') {
            EmitLocked();
            return;
        }
        if (c == '\r')
            return;
        if (used == sizeof(line) - 1)
            EmitLocked();
        line[used++] = c;
    }
};

StdoutLines& Stdout() {
    static StdoutLines instance;
    return instance;
}

struct StdoutSink final : Sink {
    void Put(char c) override {
        Stdout().PutLocked(c);
        ++total;
    }
};

s32 PrintToStdout(const char* fmt, const SysVVaList& va) {
    if (fmt == nullptr) {
        LOG_WARN("libc.internal", "printf called with a null format");
        return -1;
    }
    std::lock_guard lock(Stdout().mutex);
    StdoutSink sink;
    return static_cast<s32>(FormatV(sink, fmt, va));
}

// int printf(const char* format, ...)
//
// Declared with fixed parameters that cover every place the System V convention puts variable
// arguments: the five integer registers after the format, xmm0..xmm7, and the first stack slots.
// The stack slots are read whether or not the caller passed that many arguments; that is the
// caller's own frame, always readable. A call with more than kStackSlots stack arguments would
// print wrong values for the excess (not expected from diagnostics).
#define STACK_PARAMS(X) X(0) X(1) X(2) X(3) X(4) X(5) X(6) X(7) X(8) X(9) X(10) X(11) X(12) X(13) \
    X(14) X(15) X(16) X(17) X(18) X(19) X(20) X(21) X(22) X(23)
#define DECLARE_STACK_PARAM(i) , u64 s##i
#define STORE_STACK_PARAM(i) s##i,

PS4_ABI s32 LibcPrintf(const char* fmt, u64 g1, u64 g2, u64 g3, u64 g4, u64 g5, double f0, double f1,
                       double f2, double f3, double f4, double f5, double f6,
                       double f7 STACK_PARAMS(DECLARE_STACK_PARAM)) {
    u64 save[6 + 8 * 2] = {};
    save[0] = reinterpret_cast<u64>(fmt);
    save[1] = g1;
    save[2] = g2;
    save[3] = g3;
    save[4] = g4;
    save[5] = g5;
    const double xmm[8] = {f0, f1, f2, f3, f4, f5, f6, f7};
    for (int i = 0; i < 8; ++i)
        std::memcpy(&save[6 + 2 * i], &xmm[i], 8);
    u64 stack[] = {STACK_PARAMS(STORE_STACK_PARAM)};

    SysVVaList va;
    va.gp_offset = 8; // the format used the first integer register
    va.fp_offset = kGpEnd;
    va.overflow_arg_area = reinterpret_cast<u8*>(stack);
    va.reg_save_area = reinterpret_cast<u8*>(save);
    return PrintToStdout(fmt, va);
}
HLE_FUNCTION("libSceLibcInternal", "printf", LibcPrintf);

#undef STACK_PARAMS
#undef DECLARE_STACK_PARAM
#undef STORE_STACK_PARAM

// int vprintf(const char* format, va_list ap)
PS4_ABI s32 LibcVprintf(const char* fmt, const SysVVaList* ap) {
    if (ap == nullptr) {
        LOG_WARN("libc.internal", "vprintf called with a null va_list");
        return -1;
    }
    return PrintToStdout(fmt, *ap);
}
HLE_FUNCTION("libSceLibcInternal", "vprintf", LibcVprintf);

// int vsnprintf(char* buffer, size_t size, const char* format, va_list ap)
// Stores at most size - 1 characters plus the terminator; returns the length the whole text has.
PS4_ABI s32 LibcVsnprintf(char* buffer, u64 size, const char* fmt, const SysVVaList* ap) {
    if (fmt == nullptr || ap == nullptr || (buffer == nullptr && size != 0)) {
        LOG_WARN("libc.internal", "vsnprintf called with a null argument (buffer %p, size %llu, format %p, ap %p)",
                 static_cast<void*>(buffer), static_cast<unsigned long long>(size),
                 static_cast<const void*>(fmt), static_cast<const void*>(ap));
        if (buffer != nullptr && size != 0)
            buffer[0] = '\0';
        return -1;
    }
    BufferSink sink(buffer, size);
    FormatV(sink, fmt, *ap);
    sink.Terminate();
    return static_cast<s32>(sink.total);
}
HLE_FUNCTION("libSceLibcInternal", "vsnprintf", LibcVsnprintf);

// The object behind the C library's `stdout` (Fios2 passes its address to fflush). Nothing here
// looks inside it; it only has to exist. 256 zero bytes are more than the PS4's FILE structure.
alignas(16) u8 g_stdout_object[256];
HLE_DATA("libSceLibcInternal", "_Stdout", g_stdout_object);

// A marker object: modules reference it so the linker pulls libSceLibcInternal in. Never read for
// its value as far as is known; kept non-zero.
u64 g_need_libc_internal = 1;
HLE_DATA("libSceLibcInternal", "Need_sceLibcInternal", g_need_libc_internal);

// int fflush(FILE* stream)
// The only stream that exists here is standard output: an unfinished line goes to the log.
PS4_ABI s32 LibcFflush(void* stream) {
    if (stream != nullptr && stream != g_stdout_object)
        LOG_DEBUG("libc.internal", "fflush(%p): not the standard output object, treated as it", stream);
    StdoutLines& out = Stdout();
    std::lock_guard lock(out.mutex);
    if (out.used != 0)
        out.EmitLocked();
    return 0;
}
HLE_FUNCTION("libSceLibcInternal", "fflush", LibcFflush);

// ------------------------------------------------------------------------------------------------
// Memory
// ------------------------------------------------------------------------------------------------

// void* malloc(size_t size) / void free(void* p)
// The system C library has its own heap, separate from the game's. Here that heap is the host C
// runtime's (16-byte aligned blocks, like the PS4's). The process is linked so that host
// allocations stay far below 2^40; a block above it is reported because PS4 code may assume that
// limit.
PS4_ABI void* LibcMalloc(u64 size) {
    void* p = std::malloc(size != 0 ? size : 1);
    if (p == nullptr) {
        LOG_WARN("libc.internal", "malloc(%llu) failed", static_cast<unsigned long long>(size));
        *GuestThread::Errno() = Kernel::kENOMEM;
        return nullptr;
    }
    if (reinterpret_cast<u64>(p) >> 40 != 0) {
        static bool warned = false;
        if (!warned) {
            warned = true;
            LOG_WARN("libc.internal", "malloc returned %p, above the 2^40 limit of PS4 addresses (reported once)", p);
        }
    }
    LOG_TRACE("libc.internal", "malloc(%llu) = %p", static_cast<unsigned long long>(size), p);
    return p;
}
HLE_FUNCTION("libSceLibcInternal", "malloc", LibcMalloc);

PS4_ABI void LibcFree(void* p) {
    LOG_TRACE("libc.internal", "free(%p)", p);
    std::free(p);
}
HLE_FUNCTION("libSceLibcInternal", "free", LibcFree);

// void* memcpy(void* dst, const void* src, size_t n) / void* memset(void* dst, int value, size_t n)
PS4_ABI void* LibcMemcpy(void* dst, const void* src, u64 n) {
    return std::memcpy(dst, src, n);
}
HLE_FUNCTION("libSceLibcInternal", "memcpy", LibcMemcpy);

PS4_ABI void* LibcMemset(void* dst, s32 value, u64 n) {
    return std::memset(dst, value, n);
}
HLE_FUNCTION("libSceLibcInternal", "memset", LibcMemset);

// void __cxa_finalize(void* dso)
// Runs the exit handlers a module registered with this C library. Nothing can register one here
// (no registration function of libSceLibcInternal is imported by the game's files), so there is
// never anything to run.
PS4_ABI void LibcCxaFinalize(void* dso) {
    LOG_DEBUG("libc.internal", "__cxa_finalize(%p): no exit handlers are registered with the system C library", dso);
}
HLE_FUNCTION("libSceLibcInternal", "__cxa_finalize", LibcCxaFinalize);

// ------------------------------------------------------------------------------------------------
// Time
// ------------------------------------------------------------------------------------------------

// struct tm as the PS4's C library defines it: the nine standard fields and nothing else.
struct Ps4Tm {
    s32 tm_sec;
    s32 tm_min;
    s32 tm_hour;
    s32 tm_mday;
    s32 tm_mon;   // 0 = January
    s32 tm_year;  // years since 1900
    s32 tm_wday;  // 0 = Sunday
    s32 tm_yday;  // 0 = 1 January
    s32 tm_isdst; // > 0 daylight saving time, 0 standard time, < 0 unknown
};
static_assert(sizeof(Ps4Tm) == 36);
static_assert(offsetof(Ps4Tm, tm_year) == 20);
static_assert(offsetof(Ps4Tm, tm_isdst) == 32);

using Ps4Time = s64; // time_t: seconds since 1970-01-01 00:00:00 UTC

constexpr bool IsLeapYear(s64 year) {
    return (year % 4 == 0 && year % 100 != 0) || year % 400 == 0;
}

// Leap years in the years 1 .. year (proleptic Gregorian calendar).
constexpr s64 LeapYearsThrough(s64 year) {
    return year / 4 - year / 100 + year / 400;
}

// Days from 1 January 1970 to 1 January of `year` (negative before 1970). Valid for year >= 1.
constexpr s64 DaysBeforeYear(s64 year) {
    return 365 * (year - 1970) + LeapYearsThrough(year - 1) - LeapYearsThrough(1969);
}

// Seconds since the epoch to calendar fields in UTC. False when the year does not fit the
// structure or lies before year 1.
bool UtcFromSeconds(Ps4Time seconds, Ps4Tm* out) {
    s64 days = seconds / 86400;
    s64 rest = seconds % 86400;
    if (rest < 0) {
        rest += 86400;
        --days;
    }
    // Refuse anything outside years 1 .. 2^31 - 1 + 1900 before doing arithmetic with it.
    if (days < DaysBeforeYear(1) || days > 784'000'000'000ll)
        return false;

    // First guess from the mean year length, then corrected by at most a step or two.
    s64 year = 1970 + days / 365;
    if (year < 1)
        year = 1;
    while (DaysBeforeYear(year) > days)
        --year;
    while (DaysBeforeYear(year + 1) <= days)
        ++year;
    if (year - 1900 > 0x7FFFFFFFll)
        return false;

    const s64 day_of_year = days - DaysBeforeYear(year);
    static constexpr s32 kMonthLengths[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    s32 month = 0;
    s64 day = day_of_year;
    for (; month < 11; ++month) {
        const s32 length = kMonthLengths[month] + (month == 1 && IsLeapYear(year) ? 1 : 0);
        if (day < length)
            break;
        day -= length;
    }

    s64 weekday = (days + 4) % 7; // 1 January 1970 was a Thursday
    if (weekday < 0)
        weekday += 7;

    out->tm_sec = static_cast<s32>(rest % 60);
    out->tm_min = static_cast<s32>(rest / 60 % 60);
    out->tm_hour = static_cast<s32>(rest / 3600);
    out->tm_mday = static_cast<s32>(day) + 1;
    out->tm_mon = month;
    out->tm_year = static_cast<s32>(year - 1900);
    out->tm_wday = static_cast<s32>(weekday);
    out->tm_yday = static_cast<s32>(day_of_year);
    out->tm_isdst = 0;
    return true;
}

void ToPs4(const std::tm& host, Ps4Tm* out) {
    out->tm_sec = host.tm_sec;
    out->tm_min = host.tm_min;
    out->tm_hour = host.tm_hour;
    out->tm_mday = host.tm_mday;
    out->tm_mon = host.tm_mon;
    out->tm_year = host.tm_year;
    out->tm_wday = host.tm_wday;
    out->tm_yday = host.tm_yday;
    out->tm_isdst = host.tm_isdst;
}

// gmtime and localtime return a pointer to storage owned by the library; one block per thread.
thread_local Ps4Tm t_tm_result;

// time_t time(time_t* out)
PS4_ABI Ps4Time LibcTime(Ps4Time* out) {
    const Ps4Time now = static_cast<Ps4Time>(_time64(nullptr));
    if (out != nullptr)
        *out = now;
    return now;
}
HLE_FUNCTION("libSceLibcInternal", "time", LibcTime);

// struct tm* gmtime(const time_t* t)
PS4_ABI Ps4Tm* LibcGmtime(const Ps4Time* t) {
    if (t == nullptr || !UtcFromSeconds(*t, &t_tm_result)) {
        LOG_WARN("libc.internal", "gmtime: null pointer or time out of range");
        *GuestThread::Errno() = Kernel::kEOVERFLOW;
        return nullptr;
    }
    return &t_tm_result;
}
HLE_FUNCTION("libSceLibcInternal", "gmtime", LibcGmtime);

// struct tm* gmtime_s(const time_t* t, struct tm* result)
// The bounds-checked form: the caller supplies the structure. Null when an argument is null or
// the time cannot be represented.
PS4_ABI Ps4Tm* LibcGmtimeS(const Ps4Time* t, Ps4Tm* result) {
    if (t == nullptr || result == nullptr) {
        LOG_WARN("libc.internal", "gmtime_s: null argument");
        *GuestThread::Errno() = Kernel::kEINVAL;
        return nullptr;
    }
    if (!UtcFromSeconds(*t, result)) {
        LOG_WARN("libc.internal", "gmtime_s: time %lld out of range", static_cast<long long>(*t));
        *GuestThread::Errno() = Kernel::kEOVERFLOW;
        return nullptr;
    }
    return result;
}
HLE_FUNCTION("libSceLibcInternal", "gmtime_s", LibcGmtimeS);

// struct tm* localtime(const time_t* t)
// Local time is the host's: its time zone and daylight-saving rules stand in for the console's
// date and time settings.
PS4_ABI Ps4Tm* LibcLocaltime(const Ps4Time* t) {
    if (t == nullptr) {
        LOG_WARN("libc.internal", "localtime: null pointer");
        return nullptr;
    }
    const __time64_t host_time = *t;
    std::tm host{};
    if (_localtime64_s(&host, &host_time) != 0) {
        LOG_WARN("libc.internal", "localtime: time %lld out of the host's range", static_cast<long long>(*t));
        *GuestThread::Errno() = Kernel::kEOVERFLOW;
        return nullptr;
    }
    ToPs4(host, &t_tm_result);
    return &t_tm_result;
}
HLE_FUNCTION("libSceLibcInternal", "localtime", LibcLocaltime);

// time_t mktime(struct tm* tm)
// Interprets the fields as local time, brings them into their normal ranges, fills in the day of
// the week and of the year, and returns the time; -1 when it cannot be represented.
PS4_ABI Ps4Time LibcMktime(Ps4Tm* tm) {
    if (tm == nullptr) {
        LOG_WARN("libc.internal", "mktime: null pointer");
        return -1;
    }
    std::tm host{};
    host.tm_sec = tm->tm_sec;
    host.tm_min = tm->tm_min;
    host.tm_hour = tm->tm_hour;
    host.tm_mday = tm->tm_mday;
    host.tm_mon = tm->tm_mon;
    host.tm_year = tm->tm_year;
    host.tm_isdst = tm->tm_isdst;
    const __time64_t result = _mktime64(&host);
    if (result == -1) {
        LOG_DEBUG("libc.internal", "mktime: %d-%02d-%02d %02d:%02d:%02d cannot be represented by the host",
                  tm->tm_year + 1900, tm->tm_mon + 1, tm->tm_mday, tm->tm_hour, tm->tm_min, tm->tm_sec);
        return -1;
    }
    ToPs4(host, tm);
    return static_cast<Ps4Time>(result);
}
HLE_FUNCTION("libSceLibcInternal", "mktime", LibcMktime);

// ------------------------------------------------------------------------------------------------
// libSceLibcInternalExt
// ------------------------------------------------------------------------------------------------

// The block the game's C library hands to sceLibcHeapGetTraceInfo while it sets its heap up.
struct HeapTraceInfo {
    u64 size;              // 0x20, set by the caller
    u32 flag;              // set by the caller (1)
    u32 get_segment_info;  // out: non-zero asks the C library to query the system for a module
                           // segment (sceKernelInternalMemoryGetModuleSegmentInfo)
    u64* mspace_atomic_id_mask; // out: a 64-bit mask the C library clears and then updates
    u64* mstate_table;          // out: a table the C library stores its heap states in
};
static_assert(sizeof(HeapTraceInfo) == 0x20);
static_assert(offsetof(HeapTraceInfo, get_segment_info) == 0x0C);
static_assert(offsetof(HeapTraceInfo, mspace_atomic_id_mask) == 0x10);
static_assert(offsetof(HeapTraceInfo, mstate_table) == 0x18);

// Storage the game's C library registers its heaps in, for the system's heap tracing tools. The
// game writes here; nothing in this program reads it.
u64 g_mspace_atomic_id_mask = 0;
u64 g_mstate_table[64] = {};

// void sceLibcHeapGetTraceInfo(SceLibcHeapTraceInfo* info)
PS4_ABI void sceLibcHeapGetTraceInfo(HeapTraceInfo* info) {
    if (info == nullptr) {
        LOG_WARN("libc.internal", "sceLibcHeapGetTraceInfo: null pointer");
        return;
    }
    LOG_DEBUG("libc.internal", "sceLibcHeapGetTraceInfo(size %#llx, flag %u)",
              static_cast<unsigned long long>(info->size), info->flag);
    if (info->size < sizeof(HeapTraceInfo)) {
        LOG_WARN("libc.internal", "sceLibcHeapGetTraceInfo: block of %#llx bytes is smaller than the %#zx expected; not filled",
                 static_cast<unsigned long long>(info->size), sizeof(HeapTraceInfo));
        return;
    }
    info->get_segment_info = 0;
    info->mspace_atomic_id_mask = &g_mspace_atomic_id_mask;
    info->mstate_table = g_mstate_table;
}
HLE_FUNCTION("libSceLibcInternalExt", "sceLibcHeapGetTraceInfo", sceLibcHeapGetTraceInfo);

} // namespace
