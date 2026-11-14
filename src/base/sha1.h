// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <array>
#include <cstddef>
#include <string>

#include "base/types.h"

// SHA-1 (FIPS 180-4), written for this project. It has one job here: a PS4 symbol name becomes
// its NID through a SHA-1 digest (Loader::ComputeNid). Nothing security-related depends on it.
namespace Sha1 {

using Digest = std::array<u8, 20>;

// Incremental hashing: any number of Update calls, then Finish once.
class Hasher {
public:
    Hasher() { Reset(); }

    void Reset();
    void Update(const void* data, size_t size);
    // Pads the message and returns the digest. Call Reset before using the object again.
    Digest Finish();

private:
    void Compress(const u8* block); // one 64-byte block into state_

    u32 state_[5];
    u64 message_bytes_; // total length fed so far
    u8 pending_[64];    // bytes that do not fill a block yet
    u32 pending_size_;
};

Digest Compute(const void* data, size_t size);

// Lower-case hexadecimal text of a digest (40 characters), for logs and tests.
std::string ToHex(const Digest& digest);

} // namespace Sha1
