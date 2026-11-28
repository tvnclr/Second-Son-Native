// SPDX-License-Identifier: GPL-3.0-or-later
#include "host/sound.h"

#include <windows.h>

#include <objbase.h>

#include <audioclient.h>
#include <mmdeviceapi.h>

#include <cstdio>
#include <cstring>
#include <mutex>
#include <vector>

#include "base/log.h"
#include "core/runtime.h"

namespace Host::Sound {
namespace {

constexpr char kChannel[] = "host.sound";
constexpr u32 kRate = 48000;
constexpr REFERENCE_TIME kBufferTime = 1000000; // 100 ms, in 100 ns units

struct Device {
    std::mutex lock;
    ULONGLONG next_try = 0; // when to open the default device again (none open, or the last one failed)
    IAudioClient* client = nullptr;
    IAudioRenderClient* render = nullptr;
    UINT32 frames = 0; // the device buffer's size
    bool started = false;
    bool warned = false; // "no sound" said once, not every second
    u64 dropped = 0, played = 0;
    float peak = 0;
    ULONGLONG next_report = 0;
};

Device& GetDevice() {
    static Device device;
    return device;
}

template <class T>
void Drop(T*& object) {
    if (object != nullptr) {
        object->Release();
        object = nullptr;
    }
}

bool Open(Device& d) {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    IMMDeviceEnumerator* devices = nullptr;
    IMMDevice* speakers = nullptr;
    HRESULT hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, __uuidof(IMMDeviceEnumerator),
                                  reinterpret_cast<void**>(&devices));
    if (SUCCEEDED(hr)) {
        hr = devices->GetDefaultAudioEndpoint(eRender, eConsole, &speakers);
    }
    if (SUCCEEDED(hr)) {
        hr = speakers->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(&d.client));
    }
    Drop(speakers);
    Drop(devices);
    if (SUCCEEDED(hr)) {
        WAVEFORMATEX format{};
        format.wFormatTag = WAVE_FORMAT_IEEE_FLOAT;
        format.nChannels = 2;
        format.nSamplesPerSec = kRate;
        format.wBitsPerSample = 32;
        format.nBlockAlign = 8;
        format.nAvgBytesPerSec = kRate * 8;
        hr = d.client->Initialize(AUDCLNT_SHAREMODE_SHARED,
                                  AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY,
                                  kBufferTime, 0, &format, nullptr);
    }
    if (SUCCEEDED(hr)) {
        hr = d.client->GetBufferSize(&d.frames);
    }
    if (SUCCEEDED(hr)) {
        hr = d.client->GetService(__uuidof(IAudioRenderClient), reinterpret_cast<void**>(&d.render));
    }
    if (FAILED(hr)) {
        if (!d.warned) {
            d.warned = true;
            LOG_WARN(kChannel, "no sound: the default output device could not be opened (0x%08lx); tried again every second",
                     static_cast<unsigned long>(hr));
        }
        Drop(d.render);
        Drop(d.client);
        return false;
    }
    d.warned = false;
    LOG_INFO(kChannel, "sound goes to the default output device (48 kHz stereo, a buffer of %u frames)", d.frames);
    return true;
}

} // namespace

// The last seconds handed to Play, for SaveRecent: left and right 16-bit samples, written round
// and round.
constexpr size_t kRecentSamples = 2 * 48000 * 30; // half a minute
static std::mutex g_recent_lock;
static std::vector<s16> g_recent;
static size_t g_recent_at = 0;
static bool g_recent_full = false;

bool SaveRecent(const std::wstring& path) {
    std::vector<s16> samples(kRecentSamples); // its room is made before the lock: Play waits for the lock
    size_t count = 0;
    {
        std::lock_guard guard(g_recent_lock);
        if (g_recent.empty() || (!g_recent_full && g_recent_at == 0)) {
            return false;
        }
        if (g_recent_full) { // the oldest part first
            count = kRecentSamples - g_recent_at;
            std::memcpy(samples.data(), g_recent.data() + g_recent_at, count * sizeof(s16));
        }
        std::memcpy(samples.data() + count, g_recent.data(), g_recent_at * sizeof(s16));
        count += g_recent_at;
    }
    samples.resize(count);
    FILE* out = _wfopen(path.c_str(), L"wb");
    if (out == nullptr) {
        return false;
    }
    const u32 bytes = static_cast<u32>(samples.size() * sizeof(s16));
    const auto put32 = [out](u32 value) { std::fwrite(&value, 4, 1, out); };
    const auto put16 = [out](u16 value) { std::fwrite(&value, 2, 1, out); };
    std::fwrite("RIFF", 1, 4, out);
    put32(36 + bytes);
    std::fwrite("WAVEfmt ", 1, 8, out);
    put32(16);        // the format part's size
    put16(1);         // PCM
    put16(2);         // channels
    put32(48000);     // sample frames a second
    put32(48000 * 4); // bytes a second
    put16(4);         // bytes a sample frame
    put16(16);        // bits a sample
    std::fwrite("data", 1, 4, out);
    put32(bytes);
    std::fwrite(samples.data(), sizeof(s16), samples.size(), out);
    return std::fclose(out) == 0;
}

bool Play(const float* stereo, u32 frames) {
    {
        std::lock_guard guard(g_recent_lock);
        if (g_recent.empty()) {
            g_recent.resize(kRecentSamples);
        }
        for (u32 i = 0; i < 2 * frames; ++i) {
            const float value = stereo[i] < -1.0f ? -1.0f : stereo[i] > 1.0f ? 1.0f : stereo[i];
            g_recent[g_recent_at] = static_cast<s16>(value * 32767.0f);
            g_recent_at = (g_recent_at + 1) % kRecentSamples;
            g_recent_full = g_recent_full || g_recent_at == 0;
        }
    }
    Device& d = GetDevice();
    std::lock_guard guard(d.lock);
    for (u32 i = 0; i < 2 * frames; ++i) {
        const float level = stereo[i] < 0 ? -stereo[i] : stereo[i];
        d.peak = level > d.peak ? level : d.peak;
    }
    const ULONGLONG now = GetTickCount64();
    if (now >= d.next_report) {
        if (d.next_report != 0) {
            LOG_INFO(kChannel, "sound: %llu frames played, %llu dropped, loudest sample %.3f in the last 10 s",
                     d.played, d.dropped, d.peak);
            d.peak = 0;
        }
        d.next_report = now + 10000;
    }
    if (!Config::Get().sound) {
        return false;
    }
    // Opened again at most once a second: no device at the start, or the device went away (a
    // headset switched off). A change of the default device while the old one stays is not seen.
    if (d.client == nullptr && now >= d.next_try) {
        d.next_try = now + 1000;
        Open(d);
    }
    if (d.client == nullptr) {
        return false;
    }
    UINT32 queued = 0;
    if (const HRESULT hr = d.client->GetCurrentPadding(&queued); FAILED(hr)) {
        LOG_WARN(kChannel, "the sound device stopped (0x%08lx); it is opened again in a second",
                 static_cast<unsigned long>(hr));
        Drop(d.render);
        Drop(d.client);
        d.started = false;
        d.next_try = now + 1000;
        return false;
    }
    const u32 room = d.frames - queued;
    const u32 taken = frames < room ? frames : room;
    if (taken < frames) {
        d.dropped += frames - taken;
    }
    BYTE* target = nullptr;
    if (taken != 0 && SUCCEEDED(d.render->GetBuffer(taken, &target))) {
        std::memcpy(target, stereo, static_cast<size_t>(taken) * 8);
        d.render->ReleaseBuffer(taken, 0);
        d.played += taken;
    }
    if (!d.started && queued + taken >= d.frames / 2) { // a little ahead before it starts
        d.started = SUCCEEDED(d.client->Start());
    }
    return true;
}

} // namespace Host::Sound
