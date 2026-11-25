// SPDX-License-Identifier: GPL-3.0-or-later
// tools\check.ps1 -Exe out\gpu-timing\test.exe src\tests\gpu_timing_test.cpp

#include <cstdio>
#include <initializer_list>

#include "gpu/timing_limits.h"

namespace {

using namespace Gpu::Timing;

bool CheckRate(u64 hz) {
    DlssFailures dlss;
    u64 disabled_frame = 0, disabled_us = 0;
    u64 retry_us = 0, idle_us = 0, sweep_us = 0;
    constexpr u64 kCheckedUs = 500'000;
    for (u64 frame = 0; frame <= 11 * hz; ++frame) {
        const u64 elapsed_us = frame * 1'000'000 / hz;
        const u64 now_us = kCheckedUs + elapsed_us;
        if (disabled_frame == 0 && dlss.Record(frame + 1, now_us)) {
            disabled_frame = frame + 1;
            disabled_us = elapsed_us;
        }
        if (retry_us == 0 && TextureRetryDue(now_us, kCheckedUs)) {
            retry_us = elapsed_us;
        }
        if (idle_us == 0 && TextureIdle(now_us, kCheckedUs)) {
            idle_us = elapsed_us;
        }
        if (sweep_us == 0 && elapsed_us >= kPendingSweepUs) {
            sweep_us = elapsed_us;
        }
    }
    const u64 frame_us = (1'000'000 + hz - 1) / hz;
    const bool passed = disabled_us >= 966'666 && disabled_us < 966'666 + frame_us &&
                        (hz != 30 || disabled_frame == 30) &&
                        retry_us == 10'000'000 && idle_us == 10'000'000 + 1'000'000 / hz &&
                        sweep_us >= 2'133'333 && sweep_us < 2'133'333 + frame_us;
    std::printf("%s: %llu FPS, DLSS stops on failure frame %llu at %llu us, texture retry %llu us, "
                "idle %llu us, sweep %llu us\n",
                passed ? "PASS" : "FAIL", hz, disabled_frame, disabled_us, retry_us, idle_us, sweep_us);
    return passed;
}

bool CheckInterruptedFailures() {
    DlssFailures dlss;
    const bool first = dlss.Record(1, 0);
    const bool second = dlss.Record(2, 900'000);
    const bool resumed = dlss.Record(4, 2'000'000);
    dlss.Reset(); // a successful evaluation
    const bool after_success = dlss.Record(5, 3'000'000);
    const bool after_limit = dlss.Record(6, 3'966'666);
    const bool passed = !first && !second && !resumed && !after_success && after_limit;
    std::printf("%s: a frame without an evaluation or a successful evaluation starts a new failure interval\n",
                passed ? "PASS" : "FAIL");
    return passed;
}

} // namespace

int main() {
    bool passed = CheckInterruptedFailures();
    for (u64 hz : {30ull, 60ull, 144ull, 240ull}) {
        passed &= CheckRate(hz);
    }
    return passed ? 0 : 1;
}
