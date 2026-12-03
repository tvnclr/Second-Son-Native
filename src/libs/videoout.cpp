// SPDX-License-Identifier: GPL-3.0-or-later
#include "libs/videoout.h"

#include <atomic>
#include <cstring>
#include <deque>

#include <intrin.h>
#include <windows.h>

#include "base/log.h"
#include "core/addrspace.h"
#include "core/runtime.h"
#include "hle/hle.h"
#include "kernel/equeue.h"
#include "kernel/sync_internal.h"
#include "kernel/time.h"
#include "libs/flip_cadence.h"

// libSceVideoOut: the PS4's display output. It keeps the books a game can observe (registered
// buffers, flip counters, the pacing of flips at the display's refresh rate), so the game's frame
// loop runs as on a console. The window (host/presenter.h) reads the flip count from here; the
// pictures it shows come from the renderer.
//
// Facts this file rests on:
//
// * One output ("bus 0") that a game opens once; the handle is a small positive number.
// * A game registers up to 16 display buffers in sets that share one attribute block
//   (40 bytes: pixel format, tiling mode, aspect ratio, width, height, pitch, option).
// * A flip is asked for together with a command-buffer submission and happens at the next
//   vertical blank after the GPU finished the frame. The flip status block (64 bytes) counts
//   completed flips and tells how many are still on their way.
// * A base PS4 outputs 1920x1080 at 59.94 Hz.
// * Errors are 0x8029xxxx.
namespace VideoOut {
namespace {

constexpr const char* kLog = "lib.videoout";

constexpr s32 kErrorInvalidValue = static_cast<s32>(0x80290001);
constexpr s32 kErrorInvalidAddress = static_cast<s32>(0x80290002);
constexpr s32 kErrorResourceBusy = static_cast<s32>(0x80290009);
constexpr s32 kErrorInvalidIndex = static_cast<s32>(0x8029000A);
constexpr s32 kErrorInvalidHandle = static_cast<s32>(0x8029000B);
constexpr s32 kErrorNoEmptySlot = static_cast<s32>(0x8029000F);
constexpr s32 kErrorSlotOccupied = static_cast<s32>(0x80290010);
constexpr s32 kErrorFlipQueueFull = static_cast<s32>(0x80290012);

constexpr s32 kHandle = 1;
constexpr u32 kMaxPendingFlips = 16;
constexpr u64 kFlipEventIdent = 0x6;        // what a flip event carries as its identifier
std::atomic<float> g_gamma{1.0f};

struct BufferAttribute {
    u32 pixel_format;
    u32 tiling_mode;
    u32 aspect_ratio;
    u32 width;
    u32 height;
    u32 pitch_in_pixel;
    u32 option;
    u32 reserved0;
    u64 reserved1;
};
static_assert(sizeof(BufferAttribute) == 40);

struct FlipStatus {
    u64 count;
    u64 process_time;
    u64 tsc;
    s64 flip_arg;
    u64 submit_tsc;
    u64 reserved0;
    s32 gc_queue_num;     // flips whose frame the GPU has not finished yet
    s32 flip_pending_num; // all flips not shown yet
    s32 current_buffer;
    u32 reserved1;
};
static_assert(sizeof(FlipStatus) == 64);

struct ColorSettings {
    float gamma;
    u32 reserved[3];
};
static_assert(sizeof(ColorSettings) == 16);

struct PendingFlip {
    u32 buffer;
    s64 argument;
    u64 submit_tsc;
    bool ready; // the GPU finished the frame
    bool wait_for_presentation = false;
};

struct State {
    Kernel::Sync::Lock lock;
    bool open = false;
    std::atomic<u32> flip_rate{0}; // also read by the animation workers without this lock
    std::atomic<u64> presentation_flip{0}; // last completion with a window waiter
    Buffer buffers[kMaxBuffers];
    s32 next_group = 0;
    u64* labels = nullptr; // kMaxBuffers words in memory the game's command stream can address
    FlipStatus status{0, 0, 0, -1, 0, 0, 0, 0, -1, 0};
    std::deque<PendingFlip> flips;
    bool vblank_thread_started = false;
};

State& GetState() {
    static State* state = new State;
    return *state;
}

// At an eligible slot, complete the oldest ready flip. A rate change invalidates the old slot.
u32 VerticalBlank(u32 rate) {
    State& state = GetState();
    bool flipped = false;
    u64 process_time = 0;
    u64 presentation_flip = 0;
    s64 argument = 0;
    {
        Kernel::Sync::Guard guard(state.lock);
        const u32 current_rate = state.flip_rate.load(std::memory_order_relaxed);
        if (current_rate != rate) {
            return current_rate;
        }
        if (!state.flips.empty() && state.flips.front().ready) {
            const PendingFlip flip = state.flips.front();
            state.flips.pop_front();
            state.status.count += 1;
            if (flip.wait_for_presentation) {
                presentation_flip = state.status.count;
            }
            process_time = state.status.process_time = Kernel::Time::ProcessTimeUs();
            state.status.tsc = __rdtsc();
            state.status.submit_tsc = flip.submit_tsc;
            state.status.flip_arg = flip.argument;
            state.status.current_buffer = static_cast<s32>(flip.buffer);
            state.status.flip_pending_num = static_cast<s32>(state.flips.size());
            if (state.labels != nullptr && flip.buffer < kMaxBuffers) {
                state.labels[flip.buffer] = 0;
            }
            flipped = true;
            argument = flip.argument;
            LOG_DEBUG(kLog, "flip %llu: buffer %u, argument %lld", state.status.count, flip.buffer,
                      flip.argument);
        }
    }
    if (flipped) {
        // Event data of a flip: time in the low 12 bits, a counter in the next 4, the flip
        // argument above them.
        const u64 data = (process_time & 0xFFF) | (static_cast<u64>(argument) << 16);
        Kernel::Equeue::Trigger(kFlipEventIdent, Kernel::Equeue::kFilterVideoOut,
                                static_cast<s64>(data));
    }
    if (presentation_flip != 0) {
        state.presentation_flip.store(presentation_flip, std::memory_order_release);
        state.presentation_flip.notify_all();
    }
    return rate;
}

DWORD WINAPI VblankThread(void*) {
    SetThreadDescription(GetCurrentThread(), L"vertical blank");
    const u32 hz = Config::Get().vblank_hz;
    const u64 epoch = Kernel::Sync::MonotonicNs();
    u32 rate;
    {
        State& state = GetState();
        Kernel::Sync::Guard guard(state.lock);
        rate = state.flip_rate.load(std::memory_order_relaxed);
    }
    u64 period = FlipPeriodNs(hz, rate);
    u64 next = period;
    for (;;) {
        const u64 now = Kernel::Sync::MonotonicNs() - epoch;
        if (next > now) {
            Kernel::Sync::SleepNs(next - now);
        } else if (rate == 0 && now - next > 10 * period) {
            next = now; // the process was stopped for a while: do not replay the missed blanks
        }
        if (rate != 0) {
            const u64 woke = Kernel::Sync::MonotonicNs() - epoch;
            if (woke < next) {
                continue;
            }
            if (CappedFlipTooLate(next, woke, period)) {
                // A rate change still has to take effect when an old slot was missed.
                rate = GetState().flip_rate.load(std::memory_order_relaxed);
                period = FlipPeriodNs(hz, rate);
                next = rate == 0 ? woke + period : NextCappedFlipNs(woke, period);
                continue;
            }
        }
        const u32 current_rate = VerticalBlank(rate);
        if (current_rate == 0 && rate == 0) {
            next += period;
        } else {
            rate = current_rate;
            period = FlipPeriodNs(hz, rate);
            const u64 elapsed = Kernel::Sync::MonotonicNs() - epoch;
            next = rate == 0 ? elapsed + period : NextCappedFlipNs(elapsed, period);
        }
    }
}

bool EnsureLabels(State& state) {
    if (state.labels != nullptr) {
        return true;
    }
    const u64 address = AddrSpace::ReserveRuntime(AddrSpace::kPageSize, AddrSpace::kPageSize);
    if (address == 0 ||
        !AddrSpace::Commit(address, AddrSpace::kPageSize, AddrSpace::kRead | AddrSpace::kWrite)) {
        LOG_ERROR(kLog, "no memory for the buffer labels");
        return false;
    }
    state.labels = reinterpret_cast<u64*>(address);
    return true;
}

// PS4 sceVideoOutOpen(user, bus type, index, parameters): the main output can be opened once.
PS4_ABI s32 sceVideoOutOpen(s32 user, s32 bus_type, s32 index, const void* parameters) {
    State& state = GetState();
    Kernel::Sync::Guard guard(state.lock);
    if (bus_type != 0 || index != 0) {
        LOG_WARN(kLog, "sceVideoOutOpen(bus %d, index %d): only the main output exists", bus_type,
                 index);
        return kErrorInvalidValue;
    }
    if (state.open) {
        return kErrorResourceBusy;
    }
    if (!EnsureLabels(state)) {
        return kErrorResourceBusy;
    }
    const Config::Settings& settings = Config::Get();
    const u32 rate = settings.video_flip_rate_override == ~0u ? 0 : settings.video_flip_rate_override;
    state.flip_rate.store(rate, std::memory_order_relaxed);
    if (!state.vblank_thread_started) {
        const HANDLE thread = CreateThread(nullptr, 0, &VblankThread, nullptr, 0, nullptr);
        if (thread == nullptr) {
            return kErrorResourceBusy;
        }
        CloseHandle(thread);
        state.vblank_thread_started = true;
    }
    state.open = true;
    LOG_INFO(kLog, "sceVideoOutOpen(user %#x, parameters %p) -> handle %d; flips are paced at %.2f Hz",
             user, parameters, kHandle, 1e9 / static_cast<double>(FlipPeriodNs(settings.vblank_hz, rate)));
    return kHandle;
}

PS4_ABI s32 sceVideoOutClose(s32 handle) {
    State& state = GetState();
    Kernel::Sync::Guard guard(state.lock);
    if (handle != kHandle || !state.open) {
        return kErrorInvalidHandle;
    }
    state.open = false;
    g_gamma.store(1.0f, std::memory_order_relaxed);
    for (Buffer& buffer : state.buffers) {
        buffer = Buffer{};
    }
    LOG_INFO(kLog, "sceVideoOutClose");
    return 0;
}

// PS4 sceVideoOutGetDeviceCapabilityInfo(handle, out info): bit 0 would say the screen takes HDR.
PS4_ABI s32 sceVideoOutGetDeviceCapabilityInfo(s32 handle, u64* capability) {
    if (capability == nullptr) {
        return kErrorInvalidAddress;
    }
    *capability = 0;
    LOG_INFO(kLog, "sceVideoOutGetDeviceCapabilityInfo(%d) -> standard dynamic range", handle);
    return 0;
}

// PS4 sceVideoOutSetBufferAttribute: fills the attribute block from its arguments.
PS4_ABI void sceVideoOutSetBufferAttribute(BufferAttribute* attribute, u32 pixel_format,
                                           u32 tiling_mode, u32 aspect_ratio, u32 width,
                                           u32 height, u32 pitch_in_pixel) {
    if (attribute == nullptr) {
        return;
    }
    std::memset(attribute, 0, sizeof(*attribute));
    attribute->pixel_format = pixel_format;
    attribute->tiling_mode = tiling_mode;
    attribute->aspect_ratio = aspect_ratio;
    attribute->width = width;
    attribute->height = height;
    attribute->pitch_in_pixel = pitch_in_pixel;
}

// PS4 sceVideoOutRegisterBuffers(handle, first index, addresses, count, attribute): returns the
// number of the set.
PS4_ABI s32 sceVideoOutRegisterBuffers(s32 handle, s32 start_index, const u64* addresses,
                                       s32 count, const BufferAttribute* attribute) {
    if (addresses == nullptr || attribute == nullptr) {
        return kErrorInvalidAddress;
    }
    State& state = GetState();
    Kernel::Sync::Guard guard(state.lock);
    if (handle != kHandle || !state.open) {
        return kErrorInvalidHandle;
    }
    if (start_index < 0 || count < 1 || start_index + count > static_cast<s32>(kMaxBuffers)) {
        return kErrorInvalidValue;
    }
    for (s32 i = 0; i < count; ++i) {
        if (state.buffers[start_index + i].group >= 0) {
            return kErrorSlotOccupied;
        }
    }
    const s32 group = state.next_group++;
    for (s32 i = 0; i < count; ++i) {
        Buffer& buffer = state.buffers[start_index + i];
        buffer.address = addresses[i];
        buffer.pixel_format = attribute->pixel_format;
        buffer.tiling_mode = attribute->tiling_mode;
        buffer.width = attribute->width;
        buffer.height = attribute->height;
        buffer.pitch = attribute->pitch_in_pixel;
        buffer.group = group;
        LOG_INFO(kLog, "display buffer %d: %ux%u (pitch %u), format %#x, tiling %u, at %#llx",
                 start_index + i, buffer.width, buffer.height, buffer.pitch, buffer.pixel_format,
                 buffer.tiling_mode, buffer.address);
    }
    return group;
}

PS4_ABI s32 sceVideoOutUnregisterBuffers(s32 handle, s32 group) {
    State& state = GetState();
    Kernel::Sync::Guard guard(state.lock);
    if (handle != kHandle || !state.open) {
        return kErrorInvalidHandle;
    }
    bool any = false;
    for (Buffer& buffer : state.buffers) {
        if (buffer.group == group) {
            buffer = Buffer{};
            any = true;
        }
    }
    return any ? 0 : kErrorInvalidIndex;
}

// PS4 sceVideoOutSetFlipRate(handle, rate): 1 and 2 divide the native 59.94 Hz clock by 2 and 3.
// Rate 0 retains the port's configurable blank rate. Only the main SDR output is supported.
PS4_ABI s32 sceVideoOutSetFlipRate(s32 handle, s32 rate) {
    State& state = GetState();
    Kernel::Sync::Guard guard(state.lock);
    if (handle != kHandle || !state.open) {
        return kErrorInvalidHandle;
    }
    if (rate < 0 || rate > 2) {
        return kErrorInvalidValue;
    }
    const Config::Settings& settings = Config::Get();
    const u32 effective_rate = settings.video_flip_rate_override == ~0u
                                   ? static_cast<u32>(rate)
                                   : settings.video_flip_rate_override;
    state.flip_rate.store(effective_rate, std::memory_order_relaxed);
    LOG_INFO(kLog, "sceVideoOutSetFlipRate(%d): effective rate %u (%.2f Hz)", rate, effective_rate,
             1e9 / static_cast<double>(FlipPeriodNs(settings.vblank_hz, effective_rate)));
    return 0;
}

PS4_ABI s32 sceVideoOutGetFlipStatus(s32 handle, FlipStatus* status) {
    if (status == nullptr) {
        return kErrorInvalidAddress;
    }
    State& state = GetState();
    Kernel::Sync::Guard guard(state.lock);
    if (handle != kHandle || !state.open) {
        return kErrorInvalidHandle;
    }
    *status = state.status;
    return 0;
}

PS4_ABI s32 sceVideoOutIsFlipPending(s32 handle) {
    State& state = GetState();
    Kernel::Sync::Guard guard(state.lock);
    if (handle != kHandle || !state.open) {
        return kErrorInvalidHandle;
    }
    return state.status.flip_pending_num;
}

// PS4 sceVideoOutModeSetAny_(mode, size): "any value" for every field of an output mode block.
PS4_ABI void sceVideoOutModeSetAny(u32* mode, u32 size) {
    if (mode != nullptr && size >= 4) {
        std::memset(mode, 0xFF, size);
        mode[0] = size;
    }
}

// PS4 sceVideoOutConfigureOutputMode_(handle, reserved, mode, options, sizes): accepted as is;
// the output stays 1080p standard dynamic range.
PS4_ABI s32 sceVideoOutConfigureOutputMode(s32 handle, u32 reserved, const void* mode,
                                           const void* options, u32 mode_size, u32 options_size) {
    if (handle != kHandle) {
        return kErrorInvalidHandle;
    }
    if (reserved != 0) {
        return kErrorInvalidValue;
    }
    LOG_INFO(kLog, "sceVideoOutConfigureOutputMode(mode %p/%u, options %p/%u): accepted", mode,
             mode_size, options, options_size);
    return 0;
}

// PS4 sceVideoOutColorSettingsSetGamma_(settings, gamma).
PS4_ABI s32 sceVideoOutColorSettingsSetGamma(ColorSettings* settings, float gamma) {
    if (settings == nullptr) {
        return kErrorInvalidAddress;
    }
    if (!(gamma >= 0.1f && gamma <= 2.0f)) {
        return kErrorInvalidValue;
    }
    settings->gamma = gamma;
    return 0;
}

// PS4 sceVideoOutAdjustColor_(handle, settings): publishes gamma for the final SDR copy.
PS4_ABI s32 sceVideoOutAdjustColor(s32 handle, const ColorSettings* settings) {
    if (settings == nullptr) {
        return kErrorInvalidAddress;
    }
    if (handle != kHandle) {
        return kErrorInvalidHandle;
    }
    const float gamma = settings->gamma;
    if (!(gamma >= 0.1f && gamma <= 2.0f)) {
        return kErrorInvalidValue;
    }
    g_gamma.store(gamma, std::memory_order_relaxed);
    LOG_INFO(kLog, "sceVideoOutAdjustColor: gamma %.3f", static_cast<double>(gamma));
    return 0;
}

HLE_FUNCTION("libSceVideoOut", "sceVideoOutOpen", sceVideoOutOpen);
HLE_FUNCTION("libSceVideoOut", "sceVideoOutClose", sceVideoOutClose);
HLE_FUNCTION("libSceVideoOut", "sceVideoOutGetDeviceCapabilityInfo_",
             sceVideoOutGetDeviceCapabilityInfo);
HLE_FUNCTION("libSceVideoOut", "sceVideoOutSetBufferAttribute", sceVideoOutSetBufferAttribute);
HLE_FUNCTION("libSceVideoOut", "sceVideoOutRegisterBuffers", sceVideoOutRegisterBuffers);
HLE_FUNCTION("libSceVideoOut", "sceVideoOutUnregisterBuffers", sceVideoOutUnregisterBuffers);
HLE_FUNCTION("libSceVideoOut", "sceVideoOutSetFlipRate", sceVideoOutSetFlipRate);
HLE_FUNCTION("libSceVideoOut", "sceVideoOutGetFlipStatus", sceVideoOutGetFlipStatus);
HLE_FUNCTION("libSceVideoOut", "sceVideoOutIsFlipPending", sceVideoOutIsFlipPending);
HLE_FUNCTION("libSceVideoOut", "sceVideoOutModeSetAny_", sceVideoOutModeSetAny);
HLE_FUNCTION("libSceVideoOut", "sceVideoOutConfigureOutputMode_", sceVideoOutConfigureOutputMode);
HLE_FUNCTION("libSceVideoOut", "sceVideoOutColorSettingsSetGamma_",
             sceVideoOutColorSettingsSetGamma);
HLE_FUNCTION("libSceVideoOut", "sceVideoOutAdjustColor_", sceVideoOutAdjustColor);

} // namespace

u64 BufferLabelAddress(s32 handle, u32 buffer_index) {
    State& state = GetState();
    Kernel::Sync::Guard guard(state.lock);
    if (handle != kHandle || buffer_index >= kMaxBuffers || !EnsureLabels(state)) {
        return 0;
    }
    return reinterpret_cast<u64>(&state.labels[buffer_index]);
}

s32 QueueFlip(s32 handle, u32 buffer_index, u32 mode, s64 argument) {
    State& state = GetState();
    Kernel::Sync::Guard guard(state.lock);
    if (handle != kHandle || !state.open) {
        return kErrorInvalidHandle;
    }
    if (buffer_index >= kMaxBuffers || state.buffers[buffer_index].group < 0) {
        LOG_WARN(kLog, "flip to buffer %u, which is not registered", buffer_index);
        return kErrorInvalidIndex;
    }
    if (state.flips.size() >= kMaxPendingFlips) {
        return kErrorFlipQueueFull;
    }
    state.flips.push_back(PendingFlip{buffer_index, argument, __rdtsc(), false});
    state.status.flip_pending_num = static_cast<s32>(state.flips.size());
    state.status.gc_queue_num += 1;
    (void)mode;
    return 0;
}

u64 FlipReady(bool wait_for_presentation) {
    State& state = GetState();
    Kernel::Sync::Guard guard(state.lock);
    u64 ticket = state.status.count;
    for (PendingFlip& flip : state.flips) {
        ++ticket;
        if (!flip.ready) {
            flip.ready = true;
            if (state.status.gc_queue_num > 0) {
                state.status.gc_queue_num -= 1;
            }
            flip.wait_for_presentation =
                wait_for_presentation && state.flip_rate.load(std::memory_order_relaxed) != 0;
            return flip.wait_for_presentation ? ticket : 0;
        }
    }
    LOG_WARN(kLog, "the command stream reached a flip point, but no flip is queued");
    return 0;
}

void WaitForPresentation(u64 ticket) {
    State& state = GetState();
    u64 completed = state.presentation_flip.load(std::memory_order_acquire);
    while (completed < ticket) {
        state.presentation_flip.wait(completed, std::memory_order_acquire);
        completed = state.presentation_flip.load(std::memory_order_acquire);
    }
}

u64 FlipCount() {
    State& state = GetState();
    Kernel::Sync::Guard guard(state.lock);
    return state.status.count;
}

float OutputGamma() {
    const float override_gamma = Config::Get().video_gamma_override;
    return override_gamma == 0.0f ? g_gamma.load(std::memory_order_relaxed) : override_gamma;
}

const std::atomic<u32>& EffectiveFlipRate() {
    return GetState().flip_rate;
}

bool GetBuffer(u32 buffer_index, Buffer* out) {
    State& state = GetState();
    Kernel::Sync::Guard guard(state.lock);
    if (buffer_index >= kMaxBuffers || state.buffers[buffer_index].group < 0) {
        return false;
    }
    *out = state.buffers[buffer_index];
    return true;
}

} // namespace VideoOut
