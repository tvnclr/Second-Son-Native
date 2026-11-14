// SPDX-License-Identifier: GPL-3.0-or-later
#include "base/sha1.h"

#include <cstring>

namespace Sha1 {

namespace {

constexpr u32 RotateLeft(u32 value, int bits) {
    return (value << bits) | (value >> (32 - bits));
}

// SHA-1 works on big-endian 32-bit words.
u32 LoadWord(const u8* p) {
    return (static_cast<u32>(p[0]) << 24) | (static_cast<u32>(p[1]) << 16) |
           (static_cast<u32>(p[2]) << 8) | static_cast<u32>(p[3]);
}

void StoreWord(u8* p, u32 value) {
    p[0] = static_cast<u8>(value >> 24);
    p[1] = static_cast<u8>(value >> 16);
    p[2] = static_cast<u8>(value >> 8);
    p[3] = static_cast<u8>(value);
}

} // namespace

void Hasher::Reset() {
    state_[0] = 0x67452301u;
    state_[1] = 0xEFCDAB89u;
    state_[2] = 0x98BADCFEu;
    state_[3] = 0x10325476u;
    state_[4] = 0xC3D2E1F0u;
    message_bytes_ = 0;
    pending_size_ = 0;
}

void Hasher::Compress(const u8* block) {
    // The 80-word message schedule is kept as a ring of 16: word t only needs words t-3, t-8,
    // t-14 and t-16, which are (t+13), (t+8), (t+2) and t modulo 16.
    u32 ring[16];
    for (int i = 0; i < 16; ++i) {
        ring[i] = LoadWord(block + 4 * i);
    }

    u32 a = state_[0], b = state_[1], c = state_[2], d = state_[3], e = state_[4];
    for (int round = 0; round < 80; ++round) {
        u32 word;
        if (round < 16) {
            word = ring[round];
        } else {
            word = RotateLeft(ring[(round + 13) & 15] ^ ring[(round + 8) & 15] ^
                                  ring[(round + 2) & 15] ^ ring[round & 15],
                              1);
            ring[round & 15] = word;
        }

        u32 mix;
        u32 constant;
        if (round < 20) {
            mix = (b & c) | (~b & d); // choose
            constant = 0x5A827999u;
        } else if (round < 40) {
            mix = b ^ c ^ d; // parity
            constant = 0x6ED9EBA1u;
        } else if (round < 60) {
            mix = (b & c) | (b & d) | (c & d); // majority
            constant = 0x8F1BBCDCu;
        } else {
            mix = b ^ c ^ d;
            constant = 0xCA62C1D6u;
        }

        const u32 next = RotateLeft(a, 5) + mix + e + constant + word;
        e = d;
        d = c;
        c = RotateLeft(b, 30);
        b = a;
        a = next;
    }

    state_[0] += a;
    state_[1] += b;
    state_[2] += c;
    state_[3] += d;
    state_[4] += e;
}

void Hasher::Update(const void* data, size_t size) {
    const u8* bytes = static_cast<const u8*>(data);
    message_bytes_ += size;

    // Top up a partly filled block first.
    if (pending_size_ != 0) {
        const size_t room = sizeof(pending_) - pending_size_;
        const size_t take = size < room ? size : room;
        std::memcpy(pending_ + pending_size_, bytes, take);
        pending_size_ += static_cast<u32>(take);
        bytes += take;
        size -= take;
        if (pending_size_ < sizeof(pending_)) {
            return;
        }
        Compress(pending_);
        pending_size_ = 0;
    }

    while (size >= sizeof(pending_)) {
        Compress(bytes);
        bytes += sizeof(pending_);
        size -= sizeof(pending_);
    }

    if (size != 0) {
        std::memcpy(pending_, bytes, size);
        pending_size_ = static_cast<u32>(size);
    }
}

Digest Hasher::Finish() {
    // Padding: one 0x80 byte, zeros up to 56 bytes modulo 64, then the message length in bits as
    // a big-endian 64-bit number.
    const u64 message_bits = message_bytes_ * 8;

    u8 tail[72] = {0x80};
    const u32 used = pending_size_;
    const u32 zeros_and_marker = (used < 56) ? (56 - used) : (120 - used);
    u8 length[8];
    StoreWord(length, static_cast<u32>(message_bits >> 32));
    StoreWord(length + 4, static_cast<u32>(message_bits));

    Update(tail, zeros_and_marker);
    Update(length, sizeof(length));

    Digest digest;
    for (int i = 0; i < 5; ++i) {
        StoreWord(digest.data() + 4 * i, state_[i]);
    }
    return digest;
}

Digest Compute(const void* data, size_t size) {
    Hasher hasher;
    hasher.Update(data, size);
    return hasher.Finish();
}

std::string ToHex(const Digest& digest) {
    static constexpr char kDigits[] = "0123456789abcdef";
    std::string text;
    text.reserve(digest.size() * 2);
    for (const u8 byte : digest) {
        text.push_back(kDigits[byte >> 4]);
        text.push_back(kDigits[byte & 15]);
    }
    return text;
}

} // namespace Sha1
