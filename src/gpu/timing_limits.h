// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <atomic>

#include "base/types.h"

namespace Gpu::Timing {

// Preserve the old limits at 30 FPS. A retry was allowed on frame 300, an idle
// entry could be dropped after frame 300, and pending entries were scanned every 64 frames.
inline constexpr u64 kTextureRetryUs = 10'000'000;
inline constexpr u64 kTextureIdleUs = 10'000'000;
// Past the card's allowance (Cache::SetBudget), textures not asked for in this long may go too.
inline constexpr u64 kTexturePressureIdleUs = 3'000'000;
inline constexpr u64 kPendingSweepUs = 64 * 1'000'000 / 30;

constexpr bool TextureRetryDue(u64 now_us, u64 checked_us) {
    return now_us - checked_us >= kTextureRetryUs;
}

constexpr bool TextureIdle(u64 now_us, u64 checked_us) {
    return now_us - checked_us > kTextureIdleUs;
}

// There are 29 intervals between the first and thirtieth failed evaluations at 30 FPS.
inline constexpr u32 kDlssMinFailures = 30;
inline constexpr u64 kDlssFailureUs = (kDlssMinFailures - 1) * 1'000'000 / 30;

class DlssFailures {
public:
    // One failure a frame counts. DLSS is asked for twice in a frame (the first draw over the scene
    // and the game's last pass): a second failure in the same frame must not start the run again,
    // or a DLSS that fails every frame would never be turned off.
    bool Record(u64 frame, u64 now_us) {
        if (count_ != 0 && frame == last_frame_) {
            return count_ == kDlssMinFailures && now_us - first_us_ >= kDlssFailureUs;
        }
        if (count_ == 0 || frame - last_frame_ != 1) {
            first_us_ = now_us;
            count_ = 0;
        }
        if (count_ < kDlssMinFailures) {
            ++count_;
        }
        last_frame_ = frame;
        return count_ == kDlssMinFailures && now_us - first_us_ >= kDlssFailureUs;
    }

    void Reset() { count_ = 0; }

private:
    u64 last_frame_ = 0;
    u64 first_us_ = 0;
    u32 count_ = 0;
};

// Hide a run of incomplete frames for up to the old 240-frame limit at 30 FPS.
inline constexpr u64 kHiddenDrawUs = 8'000'000;

class HiddenDrawRun {
public:
    enum class Decision { Show, Hide, Expired };

    Decision Update(bool enabled, u32 waiting, u32 asked, u64 now_us) {
        const bool starts = waiting >= 48 && waiting * 8 >= asked;
        if (!enabled || !(starts || (active_ && waiting >= 16))) {
            active_ = expired_ = false;
            return Decision::Show;
        }
        if (expired_) {
            return Decision::Show;
        }
        if (!active_) {
            active_ = true;
            first_us_ = now_us;
        }
        if (now_us - first_us_ >= kHiddenDrawUs) {
            expired_ = true;
            return Decision::Expired;
        }
        return Decision::Hide;
    }

private:
    u64 first_us_ = 0;
    bool active_ = false;
    bool expired_ = false;
};

// The renderer records one miss per frame. Frame numbers also break the run when a frame never
// asks for a window image, e.g. because it is hidden while its draws are being prepared.
inline constexpr u64 kPresentSkipWarnUs = 3'000'000;

class PresentSkips {
public:
    // Returns the duration once per sustained run, when it first reaches the warning threshold.
    u64 Record(u64 frame, u64 now_us) {
        current_ = frame - last_frame_ == 1 ? current_ + 1 : 1;
        last_frame_ = frame;
        if (current_ == 1 || now_us - last_us_ >= kPresentSkipWarnUs) {
            first_us_ = now_us;
            warned_ = false;
        }
        last_us_ = now_us;
        if (current_ > Longest()) {
            longest_.store(current_, std::memory_order_relaxed);
        }
        total_.fetch_add(1, std::memory_order_relaxed);
        const u64 elapsed = now_us - first_us_;
        if (!warned_ && elapsed >= kPresentSkipWarnUs) {
            warned_ = true;
            return elapsed;
        }
        return 0;
    }

    u64 Total() const { return total_.load(std::memory_order_relaxed); }
    u64 Longest() const { return longest_.load(std::memory_order_relaxed); }

private:
    u64 last_frame_ = 0;
    u64 current_ = 0;
    u64 first_us_ = 0;
    u64 last_us_ = 0;
    bool warned_ = false;
    std::atomic<u64> total_{0};
    std::atomic<u64> longest_{0};
};

} // namespace Gpu::Timing
