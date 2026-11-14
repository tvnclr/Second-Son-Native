// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <cstddef>
#include <string_view>

#include "base/types.h"

// The 64 characters Sony's tools write numbers with inside symbol names. A symbol of a PS4 program
// file is named "NID#L#M": an 11-character NID (see Loader::ComputeNid) and the ids of the library
// and of the module it belongs to. All three parts use this alphabet; a character's position is
// its value ('A' = 0 ... '-' = 63).
namespace Loader {

inline constexpr char kNidAlphabet[] =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+-";
static_assert(sizeof(kNidAlphabet) == 64 + 1);

inline constexpr size_t kNidLength = 11;

// Value of an alphabet character, or -1 for any other character.
constexpr int NidDigit(char c) {
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+') return 62;
    if (c == '-') return 63;
    return -1;
}

// The number behind a library or module id as written in a symbol name. Ids are 16-bit values
// in the dynamic table; up to 63 they are one character, larger ones are written as two or three
// base-64 digits, most significant first. Returns false for text that is not such a number.
constexpr bool DecodeSymbolId(std::string_view text, u16* out) {
    if (text.empty() || text.size() > 3) {
        return false;
    }
    u32 value = 0;
    for (const char c : text) {
        const int digit = NidDigit(c);
        if (digit < 0) {
            return false;
        }
        value = value * 64 + static_cast<u32>(digit);
    }
    if (value > 0xFFFF) {
        return false;
    }
    *out = static_cast<u16>(value);
    return true;
}

} // namespace Loader
