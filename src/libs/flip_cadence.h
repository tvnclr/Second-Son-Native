// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "base/types.h"

namespace VideoOut {

inline constexpr u64 kNativeVblankNs = 16'683'350; // 59.94 Hz

constexpr u64 FlipPeriodNs(u32 vblank_hz, u32 rate) {
    if (rate != 0) {
        return kNativeVblankNs * (rate + 1);
    }
    if (vblank_hz == 0 || vblank_hz == 60) {
        return kNativeVblankNs;
    }
    return 1'000'000'000ull / (vblank_hz < 20 ? 20 : vblank_hz > 1000 ? 1000 : vblank_hz);
}

// Offset from the fixed clock's epoch to the first eligible slot strictly after now.
constexpr u64 NextCappedFlipNs(u64 elapsed_ns, u64 period_ns) {
    return elapsed_ns - elapsed_ns % period_ns + period_ns;
}

// A late wake must not bunch this completion up against the next eligible slot.
constexpr bool CappedFlipTooLate(u64 slot_ns, u64 elapsed_ns, u64 period_ns) {
    return elapsed_ns > slot_ns && elapsed_ns - slot_ns > period_ns / 2;
}

} // namespace VideoOut
