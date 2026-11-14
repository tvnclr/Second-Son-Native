// SPDX-License-Identifier: GPL-3.0-or-later
// Shared by the memory package's test programs (src/tests/memory_*.cpp). These programs link
// only the files under test; memory_test_support.cpp supplies small stand-ins for the services of
// the core package they call (the log, the export registry, the errno cell of the thread).
#pragma once

#include <type_traits>

#include "base/log.h"
#include "base/types.h"

namespace TestSupport {

// The address the code under test registered with HLE_FUNCTION / HLE_DATA, or null.
void* FindExport(const char* library, const char* name);
u32 ExportCount();

// Log lines written so far at exactly this level, and a switch to print them all.
u32 LogCount(Log::Level level);
void SetVerbose(bool verbose);

// The errno cell GuestThread::Errno() hands to the code under test.
s32& Errno();

void Section(const char* name);
void Check(bool ok, const char* text, const char* file, int line);
void CheckEqual(u64 a, u64 b, const char* text_a, const char* text_b, const char* file, int line);
int Finish(); // prints the totals; the value to return from main()

template <typename T>
u64 Bits(const T& v) {
    if constexpr (std::is_pointer_v<T>) {
        return reinterpret_cast<u64>(v);
    } else if constexpr (std::is_enum_v<T>) {
        return static_cast<u64>(static_cast<std::make_unsigned_t<std::underlying_type_t<T>>>(v));
    } else if constexpr (std::is_same_v<T, bool>) {
        return v ? 1 : 0;
    } else {
        return static_cast<u64>(static_cast<std::make_unsigned_t<T>>(v)); // no sign extension
    }
}

} // namespace TestSupport

#define CHECK(expr) ::TestSupport::Check(static_cast<bool>(expr), #expr, __FILE__, __LINE__)
#define CHECK_EQ(a, b)                                                                             \
    ::TestSupport::CheckEqual(::TestSupport::Bits(a), ::TestSupport::Bits(b), #a, #b, __FILE__, __LINE__)
