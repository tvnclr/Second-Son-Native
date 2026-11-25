// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "base/types.h"

namespace Gpu::Timing {

// Preserve the old limits at 30 FPS. A retry was allowed on frame 300, an idle
// entry could be dropped after frame 300, and pending entries were scanned every 64 frames.
inline constexpr u64 kTextureRetryUs = 10'000'000;
inline constexpr u64 kTextureIdleUs = 10'000'000;
inline constexpr u64 kPendingSweepUs = 64 * 1'000'000 / 30;

constexpr bool TextureRetryDue(u64 now_us, u64 checked_us) {
    return now_us - checked_us >= kTextureRetryUs;
}

constexpr bool TextureIdle(u64 now_us, u64 checked_us) {
    return now_us - checked_us > kTextureIdleUs;
}

// There are 29 intervals between the first and thirtieth failed evaluations at 30 FPS.
inline constexpr u64 kDlssFailureUs = 29 * 1'000'000 / 30;

class DlssFailures {
public:
    bool Record(u64 frame, u64 now_us) {
        if (last_frame_ == 0 || frame - last_frame_ > 1) {
            first_us_ = now_us;
        }
        last_frame_ = frame;
        return now_us - first_us_ >= kDlssFailureUs;
    }

    void Reset() { last_frame_ = 0; }

private:
    u64 last_frame_ = 0;
    u64 first_us_ = 0;
};

} // namespace Gpu::Timing
