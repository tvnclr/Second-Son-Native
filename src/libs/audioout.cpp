// SPDX-License-Identifier: GPL-3.0-or-later
// libSceAudioOut: PCM output ports. The game opens a port (48 kHz, a fixed number of sample frames
// per buffer) and feeds it one buffer per call from a dedicated thread; the call blocks while the
// port is still busy with the previous buffer, which is what paces the game's audio thread.
//
// This implementation keeps the ports and their timing, and sends the samples of the main port
// to the PC's speakers in stereo (host/sound.h). A port consumes exactly one buffer every length /
// sample-rate seconds, measured on an absolute clock, so the game's audio thread runs at the speed
// it would on the console.
#include <windows.h>

#include <atomic>
#include <algorithm>
#include <cmath>
#include <deque>
#include <mutex>
#include <vector>

#include "base/log.h"
#include "base/types.h"
#include "core/runtime.h"
#include "hle/hle.h"
#include "host/limiter.h"
#include "host/sound.h"
#include "libs/syslib_util.h"

namespace {

constexpr char kChannel[] = "lib.audioout";

// Error codes of the library (facility 0x8026).
constexpr s32 kErrNotOpened = static_cast<s32>(0x80260001);
constexpr s32 kErrInvalidPort = static_cast<s32>(0x80260003);
constexpr s32 kErrInvalidPointer = static_cast<s32>(0x80260004);
constexpr s32 kErrPortFull = static_cast<s32>(0x80260005);
constexpr s32 kErrInvalidSize = static_cast<s32>(0x80260006);
constexpr s32 kErrInvalidFormat = static_cast<s32>(0x80260007);
constexpr s32 kErrInvalidSampleFreq = static_cast<s32>(0x80260008);
constexpr s32 kErrInvalidVolume = static_cast<s32>(0x80260009);
constexpr s32 kErrInvalidPortType = static_cast<s32>(0x8026000A);
constexpr s32 kErrAlreadyInit = static_cast<s32>(0x8026000E);
constexpr s32 kErrNotInit = static_cast<s32>(0x8026000F);

// Port types and how many ports of each the PS4 allows.
enum PortType : s32 {
    kPortMain = 0,
    kPortBgm = 1,
    kPortVoice = 2,
    kPortPersonal = 3,
    kPortPadSpeaker = 4,
    kPortAudio3d = 126,
    kPortAux = 127,
};
int PortTypeLimit(s32 type) {
    switch (type) {
    case kPortMain:
        return 8;
    case kPortBgm:
        return 1;
    case kPortVoice:
        return 4;
    case kPortPersonal:
        return 4;
    case kPortPadSpeaker:
        return 5;
    case kPortAudio3d:
        return 1;
    case kPortAux:
        return 1;
    default:
        return 0;
    }
}

constexpr int kMaxPorts = 25;
constexpr s32 kVolume0Db = 32768;
constexpr u32 kSampleRate = 48000;
constexpr int kChannelsMax = 8;

// Data formats (low byte of the open parameter): 16-bit integer or 32-bit float samples; the
// "std" variants differ only in the order of the eight channels.
struct Format {
    const char* name;
    u8 channels;
    u8 bytes_per_sample;
};
constexpr Format kFormats[] = {
    {"s16 mono", 1, 2},   {"s16 stereo", 2, 2},   {"s16 8ch", 8, 2},     {"float mono", 1, 4},
    {"float stereo", 2, 4}, {"float 8ch", 8, 4},  {"s16 8ch std", 8, 2}, {"float 8ch std", 8, 4},
};
constexpr u32 kParamFormatMask = 0x000000FF;
constexpr u32 kParamAttrRestricted = 0x00010000;
constexpr u32 kParamAttrMixToMain = 0x00020000;

// A handle carries the port type and the slot: 0x20000000 | type << 16 | slot. Always positive.
constexpr s32 kHandleTag = 0x20000000;
constexpr s32 kHandleTagMask = 0x3F000000;

// One entry of the array sceAudioOutOutputs takes.
struct OutputParam {
    s32 handle;
    const void* data;
};
static_assert(sizeof(OutputParam) == 16);
static_assert(offsetof(OutputParam, data) == 8);

struct Port {
    s32 type = 0;
    s32 user_id = 0;
    u32 format = 0;
    u32 frames = 0;     // sample frames per buffer
    u64 period_us = 0;  // time the device needs for one buffer
    u64 busy_until = 0; // NowMicros() value at which the device has finished everything submitted
    u64 buffers = 0;    // buffers submitted so far
    s32 volume[kChannelsMax] = {};
};

std::atomic<bool> g_initialized{false};
SysLib::IdTable<Port, kMaxPorts> g_ports(0);

// Splits a handle; returns the slot or a negative error code.
s32 SlotOfHandle(s32 handle) {
    const s32 slot = handle & 0xFF;
    if ((handle & kHandleTagMask) != kHandleTag || slot >= kMaxPorts) {
        return kErrInvalidPort;
    }
    if (PortTypeLimit((handle >> 16) & 0xFF) == 0) {
        return kErrInvalidPortType;
    }
    return slot;
}

// The port whose sound goes to the PC's speakers: the first one that plays something (the game
// mixes everything into one main port). Others are counted and logged once.
std::atomic<s32> g_speaker_slot{-1};

// The controller's own speaker (a pad speaker port: the game plays some sounds there, as on the
// PS4's controller): its samples wait here, mono, and are mixed into the main sound when it
// plays, on both sides (as PC games do; no more than two buffers wait, so it never lags behind).
std::mutex g_pad_lock;
std::deque<float> g_pad_samples;

// One buffer of a port, as 48 kHz stereo float with the port's volumes, to the speakers. The eight
// channels come as left, right, centre, low frequencies, then two pairs of surround channels (the
// "std" formats swap the two pairs, which does not matter for stereo).
void ToSpeakers(s32 slot, const Port& port, const void* data) {
    if (port.type == kPortPadSpeaker) {
        if (data == nullptr || port.frames == 0) {
            return;
        }
        const Format& format = kFormats[port.format];
        std::lock_guard guard(g_pad_lock);
        for (u32 f = 0; f < port.frames; ++f) {
            float value = 0.0f;
            for (u32 c = 0; c < format.channels; ++c) {
                const u64 index = static_cast<u64>(f) * format.channels + c;
                value += (format.bytes_per_sample == 4
                              ? static_cast<const float*>(data)[index]
                              : static_cast<float>(static_cast<const s16*>(data)[index]) / 32768.0f) *
                         static_cast<float>(port.volume[c]) / static_cast<float>(kVolume0Db);
            }
            // The controller's speaker is small and quiet; at full level in the PC's speakers its sounds
            // (the drain of a core relay, above all its end) came out far louder than the game's own
            // (owner, 26/11/2026). pad_speaker_volume, in percent.
            static const float level = static_cast<float>(std::min<u32>(Config::Get().pad_speaker_volume, 200)) / 100.0f;
            g_pad_samples.push_back(level * value / static_cast<float>(format.channels));
        }
        while (g_pad_samples.size() > 2ull * port.frames) {
            g_pad_samples.pop_front();
        }
        return;
    }
    if (data == nullptr || port.frames == 0) { // a "wait until played" call brings no sound: it takes no slot
        return;
    }
    s32 speaker = g_speaker_slot.load(std::memory_order_relaxed);
    if (speaker < 0 && g_speaker_slot.compare_exchange_strong(speaker, slot)) {
        speaker = slot;
    }
    if (speaker != slot) {
        return;
    }
    const Format& format = kFormats[port.format];
    thread_local std::vector<float> stereo;
    stereo.resize(2ull * port.frames);
    const auto sample = [&](u32 frame, u32 channel) -> float {
        const u64 index = static_cast<u64>(frame) * format.channels + channel;
        const float value = format.bytes_per_sample == 4
                                ? static_cast<const float*>(data)[index]
                                : static_cast<float>(static_cast<const s16*>(data)[index]) / 32768.0f;
        return value * static_cast<float>(port.volume[channel]) / static_cast<float>(kVolume0Db);
    };
    for (u32 f = 0; f < port.frames; ++f) {
        float left = 0, right = 0;
        if (format.channels == 1) {
            left = right = sample(f, 0);
        } else if (format.channels == 2) {
            left = sample(f, 0);
            right = sample(f, 1);
        } else {
            const float centre = 0.7071f * sample(f, 2);
            left = sample(f, 0) + centre + 0.5f * (sample(f, 4) + sample(f, 6));
            right = sample(f, 1) + centre + 0.5f * (sample(f, 5) + sample(f, 7));
        }
        stereo[2ull * f] = left;
        stereo[2ull * f + 1] = right;
    }
    // What this buffer holds before anything is done to it, for the levels line below.
    static float game_peak = 0.0f, pad_peak = 0.0f, lowest_gain = 1.0f;
    for (u32 i = 0; i < 2 * port.frames; ++i) {
        game_peak = std::max(game_peak, std::fabs(stereo[i]));
    }
    {
        std::lock_guard guard(g_pad_lock); // the controller's speaker, on both sides
        for (u32 f = 0; f < port.frames && !g_pad_samples.empty(); ++f) {
            stereo[2ull * f] += g_pad_samples.front();
            stereo[2ull * f + 1] += g_pad_samples.front();
            pad_peak = std::max(pad_peak, std::fabs(g_pad_samples.front()));
            g_pad_samples.pop_front();
        }
    }
    // A limiter (host/limiter.h). The eight channels folded into two add up to more than full scale
    // in the game's loud moments (the hand scanner, the drain of a relay: 0.99 after the curve that
    // was here until 26/11/2026, which bent every sample by itself and so distorted what it held
    // back: the owner heard it as blown-out sound). The sound plays 5 ms later for it.
    static Host::Limiter limiter;
    limiter.Run(stereo.data(), port.frames);
    lowest_gain = std::min(lowest_gain, limiter.TakeLowest());
    // Every ten seconds in which the sound came near full scale: who was loud, and what was done.
    static u64 next_line = 0;
    const u64 now = SysLib::NowMicros();
    if (now >= next_line) {
        if (next_line != 0 && (game_peak >= 0.8f || pad_peak >= 0.4f || lowest_gain < 0.99f)) {
            LOG_INFO(kChannel, "sound levels in the last 10 s: the game's eight channels folded to two peaked at %.2f, "
                               "the controller's speaker at %.2f; the limiter turned the volume down to %.0f%% at most",
                     game_peak, pad_peak, 100.0f * lowest_gain);
        }
        next_line = now + 10'000'000;
        game_peak = pad_peak = 0.0f;
        lowest_gain = 1.0f;
    }
    Host::Sound::Play(stereo.data(), port.frames);
}

// Blocks the calling thread until SysLib::NowMicros() reaches `deadline_us`. Uses a high-resolution
// waitable timer (Windows 10 1803 and later) because buffers last only a few milliseconds and the
// default scheduler tick is 15.6 ms; falls back to Sleep when the timer is not available.
void SleepUntil(u64 deadline_us) {
#ifndef CREATE_WAITABLE_TIMER_HIGH_RESOLUTION
#define CREATE_WAITABLE_TIMER_HIGH_RESOLUTION 0x00000002
#endif
    struct ThreadTimer {
        HANDLE handle = nullptr;
        bool tried = false;
        ~ThreadTimer() {
            if (handle) {
                CloseHandle(handle);
            }
        }
    };
    thread_local ThreadTimer timer;
    for (;;) {
        const u64 now = SysLib::NowMicros();
        if (now >= deadline_us) {
            return;
        }
        const u64 remaining_us = deadline_us - now;
        if (!timer.tried) {
            timer.tried = true;
            timer.handle = CreateWaitableTimerExW(nullptr, nullptr,
                                                  CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                                                  TIMER_ALL_ACCESS);
            if (!timer.handle) {
                LOG_WARN(kChannel, "no high-resolution timer (error %lu): audio pacing falls back "
                                   "to Sleep and will be coarse",
                         GetLastError());
            }
        }
        if (timer.handle) {
            LARGE_INTEGER due;
            due.QuadPart = -static_cast<LONGLONG>(remaining_us * 10); // relative, 100 ns units
            if (SetWaitableTimer(timer.handle, &due, 0, nullptr, nullptr, FALSE) &&
                WaitForSingleObject(timer.handle, INFINITE) == WAIT_OBJECT_0) {
                continue;
            }
        }
        Sleep(remaining_us >= 2000 ? static_cast<DWORD>(remaining_us / 1000) : 1);
    }
}

// Books one buffer (or, with has_data false, none) on a port and returns the time the caller has
// to wait for: the moment the device finishes what was submitted before.
u64 BookBuffer(Port& port, bool has_data) {
    const u64 now = SysLib::NowMicros();
    if (port.busy_until < now) {
        port.busy_until = now; // the device was idle: the new buffer starts at once
    }
    const u64 wait_until = port.busy_until;
    if (has_data) {
        port.busy_until += port.period_us;
        ++port.buffers;
    }
    return wait_until;
}

// sceAudioOutInit: starts the library. A second call reports "already initialised" (the game's
// audio engine expects and accepts that code).
PS4_ABI s32 sceAudioOutInit() {
    if (g_initialized.exchange(true)) {
        SYSLIB_CALL(kChannel, "sceAudioOutInit() -> already initialised");
        return kErrAlreadyInit;
    }
    LOG_INFO(kChannel, "sceAudioOutInit()");
    return 0;
}
HLE_FUNCTION("libSceAudioOut", "sceAudioOutInit", sceAudioOutInit);

// sceAudioOutOpen: opens an output port. `length` is the number of sample frames of every buffer
// the game will submit (256..2048 in steps of 256), `param` carries the data format in its low
// byte and attribute bits above. Returns a positive handle.
PS4_ABI s32 sceAudioOutOpen(s32 user_id, s32 port_type, s32 index, u32 length, u32 sample_rate,
                            u32 param) {
    if (!g_initialized) {
        LOG_WARN(kChannel, "sceAudioOutOpen: library not initialised");
        return kErrNotInit;
    }
    if (length == 0 || length > 2048 || (length & 0xFF) != 0) {
        LOG_WARN(kChannel, "sceAudioOutOpen: invalid buffer length %u", length);
        return kErrInvalidSize;
    }
    const int limit = PortTypeLimit(port_type);
    if (limit == 0) {
        LOG_WARN(kChannel, "sceAudioOutOpen: invalid port type %d", port_type);
        return kErrInvalidPortType;
    }
    if (sample_rate != kSampleRate) {
        LOG_WARN(kChannel, "sceAudioOutOpen: invalid sample rate %u", sample_rate);
        return kErrInvalidSampleFreq;
    }
    const u32 format = param & kParamFormatMask;
    if (format >= sizeof(kFormats) / sizeof(kFormats[0])) {
        LOG_WARN(kChannel, "sceAudioOutOpen: invalid data format in parameter 0x%x", param);
        return kErrInvalidFormat;
    }
    if ((param & kParamAttrMixToMain) && port_type != kPortPersonal) {
        LOG_WARN(kChannel, "sceAudioOutOpen: mix-to-main attribute on port type %d", port_type);
        return kErrInvalidFormat;
    }
    if (index != 0) {
        LOG_WARN(kChannel, "sceAudioOutOpen: index %d (expected 0) accepted as is", index);
    }
    if (user_id != SysLib::kLocalUserId && user_id != SysLib::kSystemUserId) {
        LOG_WARN(kChannel, "sceAudioOutOpen: user 0x%x is not the logged-in user; accepted", user_id);
    }
    int open_of_type = 0;
    g_ports.ForEach([&](s32, Port& p) { open_of_type += p.type == port_type; });
    if (open_of_type >= limit) {
        LOG_WARN(kChannel, "sceAudioOutOpen: all %d ports of type %d are open", limit, port_type);
        return kErrPortFull;
    }
    Port port;
    port.type = port_type;
    port.user_id = user_id;
    port.format = format;
    port.frames = length;
    port.period_us = static_cast<u64>(length) * 1'000'000 / sample_rate;
    for (s32& v : port.volume) {
        v = kVolume0Db;
    }
    const s32 slot = g_ports.Add(port);
    if (slot < 0) {
        LOG_WARN(kChannel, "sceAudioOutOpen: all %d ports are open", kMaxPorts);
        return kErrPortFull;
    }
    const s32 handle = kHandleTag | (port_type << 16) | slot;
    LOG_INFO(kChannel,
             "sceAudioOutOpen(user=0x%x, type=%d, index=%d, length=%u, rate=%u, param=0x%x: %s%s) "
             "-> handle 0x%x",
             user_id, port_type, index, length, sample_rate, param, kFormats[format].name,
             (param & kParamAttrRestricted) ? ", restricted" : "", handle);
    return handle;
}
HLE_FUNCTION("libSceAudioOut", "sceAudioOutOpen", sceAudioOutOpen);

// sceAudioOutClose: closes a port.
PS4_ABI s32 sceAudioOutClose(s32 handle) {
    if (!g_initialized) {
        LOG_WARN(kChannel, "sceAudioOutClose: library not initialised");
        return kErrNotInit;
    }
    const s32 slot = SlotOfHandle(handle);
    if (slot < 0) {
        LOG_WARN(kChannel, "sceAudioOutClose: invalid handle 0x%x", handle);
        return slot;
    }
    Port port;
    if (!g_ports.Remove(slot, &port)) {
        LOG_WARN(kChannel, "sceAudioOutClose: port 0x%x is not open", handle);
        return kErrNotOpened;
    }
    // The speakers go to the next port that brings sound (a reopened main port gets another slot).
    s32 speaker = slot;
    g_speaker_slot.compare_exchange_strong(speaker, -1);
    LOG_INFO(kChannel, "sceAudioOutClose(handle=0x%x) after %llu buffers", handle,
             static_cast<unsigned long long>(port.buffers));
    return 0;
}
HLE_FUNCTION("libSceAudioOut", "sceAudioOutClose", sceAudioOutClose);

// sceAudioOutOutput: submits one buffer (length frames in the port's format) and returns once the
// port has taken it, i.e. when the previous buffer is done. A null `data` submits nothing and
// waits until everything submitted has been played. Returns the number of sample frames taken.
// The samples themselves are not read: no sound is produced yet.
PS4_ABI s32 sceAudioOutOutput(s32 handle, const void* data) {
    if (!g_initialized) {
        SYSLIB_WARN_ONCE(kChannel, "sceAudioOutOutput: library not initialised");
        return kErrNotInit;
    }
    const s32 slot = SlotOfHandle(handle);
    if (slot < 0) {
        SYSLIB_WARN_ONCE(kChannel, "sceAudioOutOutput: invalid handle 0x%x", handle);
        return slot;
    }
    u64 wait_until = 0;
    u32 frames = 0;
    if (!g_ports.With(slot, [&](Port& p) {
            wait_until = BookBuffer(p, data != nullptr);
            frames = p.frames;
            ToSpeakers(slot, p, data);
        })) {
        SYSLIB_WARN_ONCE(kChannel, "sceAudioOutOutput: port 0x%x is not open", handle);
        return kErrNotOpened;
    }
    SYSLIB_CALL(kChannel, "sceAudioOutOutput(handle=0x%x, data=%p): %u frames "
                          "(logged once)",
                handle, data, frames);
    SleepUntil(wait_until);
    return data ? static_cast<s32>(frames) : 0;
}
HLE_FUNCTION("libSceAudioOut", "sceAudioOutOutput", sceAudioOutOutput);

// sceAudioOutOutputs: sceAudioOutOutput for several ports at once (all with the same buffer
// length); returns when every port has taken its buffer. Returns the number of sample frames.
PS4_ABI s32 sceAudioOutOutputs(const OutputParam* params, u32 count) {
    if (!g_initialized) {
        SYSLIB_WARN_ONCE(kChannel, "sceAudioOutOutputs: library not initialised");
        return kErrNotInit;
    }
    if (count == 0 || count > kMaxPorts) {
        SYSLIB_WARN_ONCE(kChannel, "sceAudioOutOutputs: invalid port count %u", count);
        return kErrPortFull;
    }
    if (!params) {
        SYSLIB_WARN_ONCE(kChannel, "sceAudioOutOutputs: null parameter array");
        return kErrInvalidPointer;
    }
    // First pass: every handle must be valid, open, distinct and of the same buffer length.
    s32 slots[kMaxPorts];
    u32 frames = 0;
    for (u32 i = 0; i < count; ++i) {
        slots[i] = SlotOfHandle(params[i].handle);
        if (slots[i] < 0) {
            SYSLIB_WARN_ONCE(kChannel, "sceAudioOutOutputs: invalid handle 0x%x", params[i].handle);
            return slots[i];
        }
        for (u32 j = 0; j < i; ++j) {
            if (slots[j] == slots[i]) {
                SYSLIB_WARN_ONCE(kChannel, "sceAudioOutOutputs: handle 0x%x given twice",
                                 params[i].handle);
                return kErrInvalidPort;
            }
        }
        Port port;
        if (!g_ports.Get(slots[i], &port)) {
            SYSLIB_WARN_ONCE(kChannel, "sceAudioOutOutputs: port 0x%x is not open",
                             params[i].handle);
            return kErrNotOpened;
        }
        if (i == 0) {
            frames = port.frames;
        } else if (port.frames != frames) {
            SYSLIB_WARN_ONCE(kChannel, "sceAudioOutOutputs: ports with different buffer lengths");
            return kErrInvalidSize;
        }
    }
    // Second pass: book the buffers; wait for the port that frees up last.
    u64 wait_until = 0;
    for (u32 i = 0; i < count; ++i) {
        g_ports.With(slots[i], [&](Port& p) {
            const u64 t = BookBuffer(p, params[i].data != nullptr);
            wait_until = t > wait_until ? t : wait_until;
            ToSpeakers(slots[i], p, params[i].data);
        });
    }
    SYSLIB_CALL(kChannel, "sceAudioOutOutputs(%u ports, first handle 0x%x): %u frames each "
                          "(logged once)",
                count, params[0].handle, frames);
    SleepUntil(wait_until);
    return static_cast<s32>(frames);
}
HLE_FUNCTION("libSceAudioOut", "sceAudioOutOutputs", sceAudioOutOutputs);

// sceAudioOutSetVolume: volume of the channels selected by the bits of `flags` (bit n = channel
// n); `volumes` is indexed by channel, 0 = silent .. 32768 = 0 dB. Stored; nothing is played yet.
PS4_ABI s32 sceAudioOutSetVolume(s32 handle, s32 flags, const s32* volumes) {
    if (!g_initialized) {
        LOG_WARN(kChannel, "sceAudioOutSetVolume: library not initialised");
        return kErrNotInit;
    }
    const s32 slot = SlotOfHandle(handle);
    if (slot < 0) {
        LOG_WARN(kChannel, "sceAudioOutSetVolume: invalid handle 0x%x", handle);
        return slot;
    }
    if (!volumes) {
        LOG_WARN(kChannel, "sceAudioOutSetVolume: null volume array");
        return kErrInvalidPointer;
    }
    for (int ch = 0; ch < kChannelsMax; ++ch) {
        if ((flags & (1 << ch)) && (volumes[ch] < 0 || volumes[ch] > kVolume0Db)) {
            LOG_WARN(kChannel, "sceAudioOutSetVolume: volume %d of channel %d out of range",
                     volumes[ch], ch);
            return kErrInvalidVolume;
        }
    }
    if (!g_ports.With(slot, [&](Port& p) {
            for (int ch = 0; ch < kChannelsMax; ++ch) {
                if (flags & (1 << ch)) {
                    p.volume[ch] = volumes[ch];
                }
            }
        })) {
        LOG_WARN(kChannel, "sceAudioOutSetVolume: port 0x%x is not open", handle);
        return kErrNotOpened;
    }
    SYSLIB_CALL(kChannel, "sceAudioOutSetVolume(handle=0x%x, flags=0x%x, first volume %d)", handle,
                flags, volumes[0]);
    return 0;
}
HLE_FUNCTION("libSceAudioOut", "sceAudioOutSetVolume", sceAudioOutSetVolume);

} // namespace
