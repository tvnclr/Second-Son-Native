// SPDX-License-Identifier: GPL-3.0-or-later
#include "base/sha1.h"
#include "loader/module_image.h"
#include "loader/nid_alphabet.h"

namespace Loader {

// A PS4 program file does not store the names of the functions it imports or exports; each name
// is replaced by an 11-character NID:
//
//     digest = SHA-1(name bytes followed by 16 fixed bytes)
//     value  = the first 8 digest bytes read as a little-endian 64-bit number
//     NID    = that number written in base 64, most significant digit first, with the alphabet
//              A-Z a-z 0-9 + -
//
// 64 bits make ten full 6-bit digits and four bits left over; the eleventh digit holds those four
// bits followed by two zero bits (this is base64 of the 8 big-endian bytes without the padding).
std::string ComputeNid(std::string_view name) {
    static constexpr u8 kNameSuffix[16] = {0x51, 0x8D, 0x64, 0xA6, 0x35, 0xDE, 0xD8, 0xC1,
                                           0xE6, 0xB0, 0x39, 0xB1, 0xC3, 0xE5, 0x52, 0x30};

    Sha1::Hasher hasher;
    hasher.Update(name.data(), name.size());
    hasher.Update(kNameSuffix, sizeof(kNameSuffix));
    const Sha1::Digest digest = hasher.Finish();

    u64 value = 0;
    for (int i = 0; i < 8; ++i) {
        value |= static_cast<u64>(digest[i]) << (8 * i);
    }

    // Digit i covers bits [60 - 6i, 66 - 6i) of the 66-bit number (value << 2).
    std::string nid(kNidLength, kNidAlphabet[0]);
    for (int i = 0; i < static_cast<int>(kNidLength); ++i) {
        const int low_bit = 60 - 6 * i;
        const u64 digit = low_bit >= 2 ? (value >> (low_bit - 2)) : (value << (2 - low_bit));
        nid[i] = kNidAlphabet[digit & 0x3F];
    }
    return nid;
}

} // namespace Loader
