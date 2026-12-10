// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// The size limit of the bundle of translations (renderer.cpp, TranslationBundle). Its reader,
// LoadBundle, takes the file in one read of at most kMostBytes. A file larger than that cannot be
// read, counts as absent, and the next start would make it whole again, start after start: the
// wear the bundle's append-only rule ended (CHANGELOG 09/12/2026; the judge, 10/12/2026). So the
// writer never makes the file larger than its reader takes, and writes nothing to a file that is
// already larger.
#include <cstddef>
#include <cstdint>

namespace Gpu::BundleLimit {

inline constexpr std::uint64_t kMostBytes = (2ull << 30) - 1;

// How many of `count` entries (entry_bytes[i] each, their heads included), written one after
// the other from byte `from` on, keep the file within `most` bytes.
inline std::size_t EntriesThatFit(std::uint64_t from, const std::uint64_t* entry_bytes, std::size_t count,
                                  std::uint64_t most = kMostBytes) {
    std::size_t n = 0;
    std::uint64_t end = from;
    while (n < count && end <= most && entry_bytes[n] <= most - end) {
        end += entry_bytes[n];
        ++n;
    }
    return n;
}

// Whether a file of this size is too large for the reader.
inline constexpr bool TooBigToRead(std::uint64_t file_bytes, std::uint64_t most = kMostBytes) {
    return file_bytes > most;
}

} // namespace Gpu::BundleLimit
