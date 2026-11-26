// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <algorithm>
#include <cmath>
#include <vector>

#include "base/types.h"

// A limiter for 48 kHz stereo float sound: the volume itself is turned down for as long as the
// sound is louder than the ceiling, both sides together, and comes back up in about a fifth of a
// second. The level of the sound a little ahead is followed (what comes out is what went in
// kAhead sample frames before), so the volume is already down when a peak comes out. A passage
// under the ceiling comes out as it went in, only later.
//
// It took the place of a curve that bent every sample by itself (26/11/2026): that held the
// sound under full scale too, but changed the shape of every wave it held back, which is heard
// as blown-out sound.
namespace Host {

class Limiter {
public:
    static constexpr u32 kAhead = 240;       // sample frames looked ahead: 5 ms
    static constexpr float kCeiling = 0.89f; // 1 dB under full scale

    // `frames` pairs of left and right samples, changed in place.
    void Run(float* stereo, u32 frames) {
        for (u32 f = 0; f < frames; ++f) {
            // A sample that is no number (infinite, or not a number at all) counts as silence: an
            // infinite one would hold the level, and so the volume, at nothing for ever.
            const float left = std::isfinite(stereo[2ull * f]) ? stereo[2ull * f] : 0.0f;
            const float right = std::isfinite(stereo[2ull * f + 1]) ? stereo[2ull * f + 1] : 0.0f;
            const float size = std::max(std::fabs(left), std::fabs(right));
            level_ = size > level_ ? size : level_ * fall_;
            const float wanted = level_ > kCeiling ? kCeiling / level_ : 1.0f;
            gain_ += (wanted - gain_) * (wanted < gain_ ? attack_ : recover_);
            lowest_ = std::min(lowest_, gain_);
            const float out_left = delay_[2ull * at_] * gain_, out_right = delay_[2ull * at_ + 1] * gain_;
            delay_[2ull * at_] = left;
            delay_[2ull * at_ + 1] = right;
            at_ = (at_ + 1) % kAhead;
            stereo[2ull * f] = std::clamp(out_left, -1.0f, 1.0f); // what the volume did not reach in time
            stereo[2ull * f + 1] = std::clamp(out_right, -1.0f, 1.0f);
        }
    }

    // The lowest volume since the last call (1: never turned down), for a log line.
    float TakeLowest() {
        const float lowest = lowest_;
        lowest_ = 1.0f;
        return lowest;
    }

private:
    std::vector<float> delay_ = std::vector<float>(2ull * kAhead, 0.0f);
    u32 at_ = 0;
    float level_ = 0.0f, gain_ = 1.0f, lowest_ = 1.0f;
    float fall_ = std::exp(-1.0f / (0.20f * 48000.0f));
    float attack_ = 1.0f - std::exp(-1.0f / (static_cast<float>(kAhead) / 4.0f));
    float recover_ = 1.0f - std::exp(-1.0f / (0.05f * 48000.0f));
};

} // namespace Host
