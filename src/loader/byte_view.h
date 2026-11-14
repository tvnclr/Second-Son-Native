// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <string>
#include <string_view>
#include <type_traits>

#include "base/types.h"

// Small tools shared by the pieces of the program-file reader: a window onto the file's bytes
// that never reads outside itself, and the way a parsing step reports why it gave up.
namespace Loader {

// A read-only window onto bytes of the file. Every access is range-checked and returns false
// instead of touching memory outside the window, so a damaged file cannot crash the reader.
// The PS4 and this host are both little-endian: records are copied out as they are.
class ByteView {
public:
    constexpr ByteView() = default;
    constexpr ByteView(const u8* data, u64 size) : data_(data), size_(size) {}

    constexpr const u8* Data() const { return data_; }
    constexpr u64 Size() const { return size_; }

    // True when [offset, offset + size) lies inside the window (safe against overflow).
    constexpr bool Holds(u64 offset, u64 size) const {
        return offset <= size_ && size <= size_ - offset;
    }

    // A narrower window; false when it does not fit.
    constexpr bool Slice(u64 offset, u64 size, ByteView* out) const {
        if (!Holds(offset, size)) {
            return false;
        }
        *out = ByteView(data_ + offset, size);
        return true;
    }

    // Copies one fixed-layout record.
    template <typename T>
    bool Read(u64 offset, T* out) const {
        static_assert(std::is_trivially_copyable_v<T>);
        if (!Holds(offset, sizeof(T))) {
            return false;
        }
        std::memcpy(out, data_ + offset, sizeof(T));
        return true;
    }

    // The NUL-terminated text that starts at `offset`. False when the offset is outside the
    // window or the text is not terminated before the window ends.
    bool Text(u64 offset, std::string_view* out) const {
        if (offset >= size_) {
            return false;
        }
        const u8* start = data_ + offset;
        const void* end = std::memchr(start, 0, static_cast<size_t>(size_ - offset));
        if (end == nullptr) {
            return false;
        }
        *out = std::string_view(reinterpret_cast<const char*>(start),
                                static_cast<size_t>(static_cast<const u8*>(end) - start));
        return true;
    }

private:
    const u8* data_ = nullptr;
    u64 size_ = 0;
};

// Stores a formatted message in `error` (when one was asked for) and returns false, so a parsing
// step can end with "return Fail(error, ...)". The message names the table that is wrong.
__attribute__((format(printf, 2, 3))) inline bool Fail(std::string* error, const char* fmt, ...) {
    char text[640];
    va_list args;
    va_start(args, fmt);
    std::vsnprintf(text, sizeof(text), fmt, args);
    va_end(args);
    if (error != nullptr) {
        *error = text;
    }
    return false;
}

} // namespace Loader
