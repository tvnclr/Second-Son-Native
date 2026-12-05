// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/camera_timing.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <limits>
#include <span>

#include <windows.h>

#include "base/log.h"
#include "core/addrspace.h"
#include "core/modules.h"
#include "core/runtime.h"

namespace CameraTiming {
namespace {

constexpr u64 kImage = AddrSpace::kImageBase;
constexpr u64 kCameraClock = kImage + 0xe16290;
constexpr u64 kUpdateNumber = kImage + 0x1d20384;
constexpr u64 kNativeReset = kImage + 0x130960;
constexpr u64 kNativeConstants = kImage + 0x11e5d0;
constexpr u64 kCameraMean = kImage + 0x1301c8;
constexpr u64 kCameraMeanEnd = kImage + 0x1301fc;
constexpr std::array<u64, 6> kCameraResetCalls{
    kImage + 0x12dea7, kImage + 0x12deb8, kImage + 0x131bc5,
    kImage + 0x131bd6, kImage + 0x131be7, kImage + 0x131bf8,
};
struct BlurUpload {
    u64 call;
    u64 shutter_math;
};
constexpr std::array<BlurUpload, 2> kBlurUploads{{
    {kImage + 0x1a99a9, kImage + 0x1a998c},
    {kImage + 0x1a9cde, kImage + 0x1a9cc4},
}};

constexpr u32 kTicksPerSecond = 1440;
constexpr u32 kTicksPerSample = kTicksPerSecond / 30;
constexpr u32 kMaxSamples = 9;
constexpr float kShutterSeconds = 0.0166f;

template <typename T>
T Read(u64 address) {
    T value;
    std::memcpy(&value, reinterpret_cast<const void*>(address), sizeof(value));
    return value;
}

template <typename T>
void Write(u64 address, T value) {
    std::memcpy(reinterpret_cast<void*>(address), &value, sizeof(value));
}

struct FilterHistory {
    u64 owner = 0;
    u32 count = 0;
    u32 next = 0;
    u32 last_update = 0;
    u32 last_tick = 0;
    double sum = 0;
    std::array<float, kMaxSamples * kTicksPerSample> values{};
};

SRWLOCK g_filter_lock = SRWLOCK_INIT;
std::array<FilterHistory, 32> g_filters;
size_t g_next_replace = 0;

FilterHistory& HistoryFor(u64 owner) {
    FilterHistory* free = nullptr;
    for (auto& history : g_filters) {
        if (history.owner == owner) {
            return history;
        }
        if (!history.owner && !free) {
            free = &history;
        }
    }
    if (!free) {
        free = &g_filters[g_next_replace];
        g_next_replace = (g_next_replace + 1) % g_filters.size();
    }
    free->owner = owner;
    free->count = 0;
    return *free;
}

// Called in the guest filter after mapping the input and before the native slew limiter.
// The native sample ring still receives every sample for the game's reset and fallback paths.
float PS4_ABI UpdateCameraMean(u64 filter, float sample) noexcept {
    const u64 ring = Read<u64>(filter + 0x40);
    const u32 count = Read<u32>(filter + 0x48);
    const u32 index = Read<u32>(filter + 0x58);
    if (!ring || index >= count) {
        return sample;
    }
    const float old_sample = Read<float>(ring + sizeof(float) * index);
    const float native_sum = (Read<float>(filter + 0x5c) - old_sample) + sample;

    float mean = native_sum / static_cast<float>(count);
    if (count <= kMaxSamples && std::isfinite(sample)) {
        const u32 update = Read<u32>(kUpdateNumber);
        const u32 tick = Read<u32>(kCameraClock + 0x14);
        const float dt = Read<float>(kCameraClock + 0x18);
        const u32 window = count * kTicksPerSample;
        AcquireSRWLockExclusive(&g_filter_lock);
        FilterHistory& history = HistoryFor(filter);
        if (history.count != count) {
            // Rebuild from the native ring in oldest-first order, including its reset seed.
            history.count = count;
            history.next = 0;
            history.last_update = update - 2;
            history.sum = 0;
            for (u32 i = 0; i < count; ++i) {
                const float previous = Read<float>(ring + sizeof(float) * ((index + i) % count));
                std::fill_n(history.values.begin() + i * kTicksPerSample, kTicksPerSample, previous);
                history.sum += static_cast<double>(previous) * kTicksPerSample;
            }
        }
        if (update != history.last_update) {
            u32 elapsed = 0;
            if (std::isfinite(dt) && dt > 0) {
                // After an inactive interval, age the history only by this visit's delta.
                elapsed = update - history.last_update == 1 ? std::min(tick - history.last_tick, window)
                    : static_cast<u32>(std::min(dt * kTicksPerSecond + 0.5f, static_cast<float>(window)));
            }
            for (u32 i = 0; i < elapsed; ++i) {
                float& previous = history.values[history.next];
                history.sum += static_cast<double>(sample) - previous;
                previous = sample;
                if (++history.next == window) {
                    history.next = 0;
                }
            }
            history.last_update = update;
            history.last_tick = tick;
        }
        mean = static_cast<float>(history.sum / window);
        ReleaseSRWLockExclusive(&g_filter_lock);
    }
    Write(ring + sizeof(float) * index, sample);
    Write(filter + 0x58, (index + 1) % count);
    Write(filter + 0x5c, native_sum);
    return mean;
}

void PS4_ABI ResetCameraHistory(u64 filter, s32 count) noexcept {
    using Reset = void (PS4_ABI *)(u64, s32);
    reinterpret_cast<Reset>(kNativeReset)(filter, count);
    AcquireSRWLockExclusive(&g_filter_lock);
    for (auto& history : g_filters) {
        if (history.owner == filter) {
            history.owner = 0;
            break;
        }
    }
    ReleaseSRWLockExclusive(&g_filter_lock);
}

void PS4_ABI UploadBlurShutter(u64 constants, u32 slot, const float* values, s32 count) noexcept {
    using Upload = void (PS4_ABI *)(u64, u32, const float*, s32);
    const float dt = Read<float>(kCameraClock + 0x18);
    // On short, valid updates the guest has already computed the authored exposure (gain 1).
    // Bound the extra gain at the equivalent of 240 updates/s and preserve the invalid-delta path.
    if (count == 1 && dt > 0.0001f && dt < kShutterSeconds) {
        const float scaled = *values * (kShutterSeconds / std::max(dt, 1.0f / 240.0f));
        reinterpret_cast<Upload>(kNativeConstants)(constants, slot, &scaled, count);
    } else {
        reinterpret_cast<Upload>(kNativeConstants)(constants, slot, values, count);
    }
}

bool Calls(u64 site, u64 target) {
    const auto displacement = static_cast<s32>(static_cast<s64>(target) - static_cast<s64>(site + 5));
    return Read<u8>(site) == 0xe8 && Read<s32>(site + 1) == displacement;
}

void Branch(u64 site, u8 opcode, u64 target) {
    Write(site, opcode);
    Write(site + 1, static_cast<s32>(static_cast<s64>(target) - static_cast<s64>(site + 5)));
}

void FarJump(u64 site, u64 target) {
    constexpr u8 kJump[] = {0xff, 0x25, 0, 0, 0, 0}; // jmp qword ptr [rip]
    std::memcpy(reinterpret_cast<void*>(site), kJump, sizeof(kJump));
    Write(site + sizeof(kJump), target);
}

u64 ReserveStub(const Modules::Module& module, u64 site) {
    const u64 page = AddrSpace::Reserve(module.base + module.size + 64_MB, AddrSpace::kPageSize,
                                       AddrSpace::kPageSize, false);
    const s64 span = static_cast<s64>(page) - static_cast<s64>(site);
    if (page && std::abs(span) < std::numeric_limits<s32>::max() - 1_MB &&
        AddrSpace::Commit(page, AddrSpace::kPageSize, AddrSpace::kRead | AddrSpace::kWrite)) {
        return page;
    }
    if (page) {
        AddrSpace::Release(page, AddrSpace::kPageSize);
    }
    return 0;
}

bool SealStub(u64 page) {
    if (!AddrSpace::Protect(page, AddrSpace::kPageSize, AddrSpace::kRead | AddrSpace::kExec) ||
        !FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<const void*>(page), AddrSpace::kPageSize)) {
        AddrSpace::Release(page, AddrSpace::kPageSize);
        return false;
    }
    return true;
}

bool InstallCameraFilter(const Modules::Module& module) {
    constexpr u8 kMeanStart[] = {0xc5, 0xf9, 0x6e, 0xda, 0xc5, 0xe2, 0x5c, 0x1c, 0x81};
    constexpr u8 kMeanEnd[] = {0xc5, 0xda, 0x5e, 0xdb, 0xc5, 0xe2, 0x59, 0xc0, 0xc5, 0xf2, 0x58, 0xc0};
    if (std::memcmp(reinterpret_cast<const void*>(kCameraMean), kMeanStart, sizeof(kMeanStart)) != 0 ||
        std::memcmp(reinterpret_cast<const void*>(kCameraMeanEnd - 4), kMeanEnd, sizeof(kMeanEnd)) != 0 ||
        !std::ranges::all_of(kCameraResetCalls, [](u64 site) { return Calls(site, kNativeReset); })) {
        return false;
    }
    const u64 page = ReserveStub(module, kCameraMean);
    if (!page) {
        return false;
    }
    // The guest already aligned rsp and saved rbx. Preserve the two live SIMD values across
    // the call and put the new mean in xmm3. The guest still remaps it and runs its slew stage.
    constexpr u8 kBefore[] = {
        0x48, 0x83, 0xec, 0x20,             // sub rsp, 0x20
        0xc5, 0xf8, 0x29, 0x04, 0x24,      // vmovaps [rsp], xmm0
        0xc5, 0xf8, 0x29, 0x4c, 0x24, 0x10, // vmovaps [rsp+0x10], xmm1
        0xc5, 0xf8, 0x28, 0xc2,            // vmovaps xmm0, xmm2
        0x48, 0x89, 0xdf,                  // mov rdi, rbx
        0x48, 0xb8,                        // mov rax, imm64
    };
    constexpr u8 kAfter[] = {
        0xff, 0xd0,                        // call rax
        0xc5, 0xf8, 0x28, 0xd8,            // vmovaps xmm3, xmm0
        0xc5, 0xf8, 0x28, 0x04, 0x24,      // vmovaps xmm0, [rsp]
        0xc5, 0xf8, 0x28, 0x4c, 0x24, 0x10, // vmovaps xmm1, [rsp+0x10]
        0x48, 0x83, 0xc4, 0x20,            // add rsp, 0x20
        0xc5, 0xfa, 0x10, 0x53, 0x64,      // vmovss xmm2, [rbx+0x64]
    };
    const u64 reset_stub = page + 0x80;
    const u64 after = page + sizeof(kBefore) + sizeof(u64);
    std::memcpy(reinterpret_cast<void*>(page), kBefore, sizeof(kBefore));
    Write(page + sizeof(kBefore), reinterpret_cast<u64>(&UpdateCameraMean));
    std::memcpy(reinterpret_cast<void*>(after), kAfter, sizeof(kAfter));
    Branch(after + sizeof(kAfter), 0xe9, kCameraMeanEnd);
    FarJump(reset_stub, reinterpret_cast<u64>(&ResetCameraHistory));
    if (!SealStub(page)) {
        return false;
    }
    Branch(kCameraMean, 0xe9, page);
    for (const u64 site : kCameraResetCalls) {
        Branch(site, 0xe8, reset_stub);
    }
    return true;
}

bool InstallMotionBlur(const Modules::Module& module) {
    constexpr u8 kShutterMath[] = {0xb9, 1, 0, 0, 0, 0xc5, 0xfa, 0x5f, 0xc1, 0xc5, 0xf2, 0x5e, 0xc0};
    for (const auto& upload : kBlurUploads) {
        if (!Calls(upload.call, kNativeConstants) ||
            std::memcmp(reinterpret_cast<const void*>(upload.shutter_math), kShutterMath, sizeof(kShutterMath)) != 0) {
            return false;
        }
    }
    const u64 page = ReserveStub(module, kBlurUploads.front().call);
    if (!page) {
        return false;
    }
    FarJump(page, reinterpret_cast<u64>(&UploadBlurShutter));
    if (!SealStub(page)) {
        return false;
    }
    for (const auto& upload : kBlurUploads) {
        Branch(upload.call, 0xe8, page);
    }
    return true;
}

} // namespace

void Install(const Modules::Module& module) {
    const auto& config = Config::Get();
    if (module.name != "eboot.bin" || (!config.camera_filter_time_window && !config.motion_blur_time_scale)) {
        return;
    }
    const bool compatible = module.base == kImage && module.size >= kUpdateNumber - kImage + sizeof(u32);
    if (config.camera_filter_time_window) {
        if (compatible && InstallCameraFilter(module)) {
            LOG_INFO("linker", "camera_filter_time_window: using the game's 30 Hz camera filter windows in seconds");
        } else {
            LOG_WARN("linker", "camera_filter_time_window: could not install the update 1.07 camera filter hooks");
        }
    }
    if (config.motion_blur_time_scale) {
        if (compatible && InstallMotionBlur(module)) {
            LOG_INFO("linker", "motion_blur_time_scale: normalizing the blur shutter above 60 base FPS");
        } else {
            LOG_WARN("linker", "motion_blur_time_scale: could not install both update 1.07 blur hooks");
        }
    }
}

} // namespace CameraTiming
