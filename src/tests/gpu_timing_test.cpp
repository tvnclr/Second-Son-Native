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
    const bool after_hitch = dlss.Record(6, 4'200'000);
    bool early_disable = false;
    for (u64 frame = 7; frame < 34; ++frame) {
        early_disable |= dlss.Record(frame, 4'200'000 + (frame - 6) * 1000);
    }
    const bool sustained = dlss.Record(34, 4'228'000);
    const bool after_gap = dlss.Record(36, 7'000'000);
    const bool passed = !first && !second && !resumed && !after_success && !after_hitch &&
                        !early_disable && sustained && !after_gap;
    std::printf("%s: DLSS needs 30 consecutive failures as well as elapsed time\n",
                passed ? "PASS" : "FAIL");
    return passed;
}

// DLSS is asked for twice in a frame. Two failures in each frame must count as one, and a DLSS that
// fails in every frame must still be turned off (it never was while the second call restarted the run).
bool CheckTwoFailuresAFrame() {
    DlssFailures dlss;
    bool off = false;
    u64 off_frame = 0;
    for (u64 frame = 1; frame <= 60 && !off; ++frame) {
        const u64 now_us = frame * 1'000'000 / 30;
        const bool first = dlss.Record(frame, now_us);
        const bool second = dlss.Record(frame, now_us + 500);
        if (first || second) {
            off = true;
            off_frame = frame;
        }
    }
    const bool passed = off && off_frame == 30;
    std::printf("%s: two failures a frame turn DLSS off on frame %llu (30 expected)\n", passed ? "PASS" : "FAIL",
                static_cast<unsigned long long>(off_frame));
    return passed;
}

bool CheckHiddenDrawRun(u64 hz) {
    using Decision = HiddenDrawRun::Decision;
    HiddenDrawRun run;
    bool passed = run.Update(true, 16, 256, 0) == Decision::Show;
    for (u64 frame = 0; frame < 8 * hz; ++frame) {
        passed &= run.Update(true, frame == 0 ? 48 : 16, 256, frame * 1'000'000 / hz) == Decision::Hide;
    }
    passed &= run.Update(true, 16, 256, 8'000'000) == Decision::Expired;
    passed &= run.Update(true, 48, 256, 9'000'000) == Decision::Show;
    passed &= run.Update(true, 15, 256, 9'020'000) == Decision::Show;
    passed &= run.Update(true, 48, 256, 9'040'000) == Decision::Hide;
    passed &= run.Update(false, 48, 256, 9'060'000) == Decision::Show;
    std::printf("%s: %llu FPS, incomplete frames are hidden for up to 8 seconds\n", passed ? "PASS" : "FAIL", hz);
    return passed;
}

bool CheckPresentSkips() {
    PresentSkips skips;
    bool passed = skips.Total() == 0 && skips.Longest() == 0;
    for (u64 frame : {2ull, 3ull, 4ull, 6ull, 9ull, 10ull}) {
        skips.Record(frame, frame * 1000);
    }
    passed &= skips.Total() == 6 && skips.Longest() == 3;
    for (u64 frame : {11ull, 12ull}) {
        skips.Record(frame, frame * 1000);
    }
    passed &= skips.Total() == 8 && skips.Longest() == 4;
    std::printf("%s: presentation misses preserve their total and longest consecutive run\n", passed ? "PASS" : "FAIL");
    return passed;
}

bool CheckPresentSkipWarning() {
    PresentSkips skips;
    bool passed = skips.Record(1, 0) == 0 && skips.Record(2, 2'000'000) == 0;
    // Frame 3 was shown or never asked for an image. Time from the old run does not carry over.
    passed &= skips.Record(4, 2'500'000) == 0 && skips.Record(5, 4'000'000) == 0 &&
              skips.Record(6, 5'499'999) == 0 && skips.Record(7, 5'500'000) == 3'000'000;
    passed &= skips.Record(8, 6'000'000) == 0;
    // Frame numbers can stay consecutive across a pause with no frames.
    passed &= skips.Record(9, 10'000'000) == 0 && skips.Record(10, 12'000'000) == 0 &&
              skips.Record(11, 13'000'000) == 3'000'000 && skips.Record(12, 14'000'000) == 0;
    std::printf("%s: sustained window-image misses warn once per run after 3 seconds\n", passed ? "PASS" : "FAIL");
    return passed;
}

} // namespace

int main() {
    bool passed = CheckInterruptedFailures();
    passed &= CheckTwoFailuresAFrame();
    passed &= CheckPresentSkips();
    passed &= CheckPresentSkipWarning();
    for (u64 hz : {30ull, 60ull, 144ull, 240ull}) {
        passed &= CheckRate(hz);
        passed &= CheckHiddenDrawRun(hz);
    }
    return passed ? 0 : 1;
}
