// SPDX-License-Identifier: GPL-3.0-or-later
#include "host/sound.h"

#include <windows.h>

#include <objbase.h>

#include <audioclient.h>
#include <mmdeviceapi.h>

#include <cstring>
#include <mutex>

#include "base/log.h"
#include "core/runtime.h"

namespace Host::Sound {
namespace {

constexpr char kChannel[] = "host.sound";
constexpr u32 kRate = 48000;
constexpr REFERENCE_TIME kBufferTime = 1000000; // 100 ms, in 100 ns units

struct Device {
    std::mutex lock;
    bool tried = false;
    IAudioClient* client = nullptr;
    IAudioRenderClient* render = nullptr;
    UINT32 frames = 0; // the device buffer's size
    bool started = false;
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
        LOG_WARN(kChannel, "no sound: the default output device could not be opened (0x%08lx)",
                 static_cast<unsigned long>(hr));
        Drop(d.render);
        Drop(d.client);
        return false;
    }
    LOG_INFO(kChannel, "sound goes to the default output device (48 kHz stereo, a buffer of %u frames)", d.frames);
    return true;
}

} // namespace

bool Play(const float* stereo, u32 frames) {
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
    if (!d.tried) {
        d.tried = true;
        Open(d);
    }
    if (d.client == nullptr) {
        return false;
    }
    UINT32 queued = 0;
    if (FAILED(d.client->GetCurrentPadding(&queued))) {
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
