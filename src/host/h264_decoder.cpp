// SPDX-License-Identifier: GPL-3.0-or-later
#include "host/h264_decoder.h"

#include <windows.h>

#include <objbase.h>

#include <mfapi.h>
#include <mferror.h>
#include <mftransform.h>
#include <wmcodecdsp.h>

#include <cstdio>
#include <cstring>
#include <deque>
#include <vector>

// The decoder is the usual Media Foundation transform: compressed samples in (ProcessInput),
// pictures out (ProcessOutput) into samples the caller provides, with "needs more input" while
// it is still collecting the pictures it reorders, and "stream change" when it learns the real
// picture format from the stream. It runs without a Direct3D device, so it decodes in software
// into system memory.
namespace Host {
namespace {

using MFStartupFunction = HRESULT(WINAPI*)(ULONG, DWORD);
using MFCreateSampleFunction = HRESULT(WINAPI*)(IMFSample**);
using MFCreateMemoryBufferFunction = HRESULT(WINAPI*)(DWORD, IMFMediaBuffer**);
using MFCreateMediaTypeFunction = HRESULT(WINAPI*)(IMFMediaType**);

// mfplat.dll, loaded once; editions of Windows without it get a clear error instead of a program
// that does not start.
struct Platform {
    bool ok = false;
    std::string error;
    MFCreateSampleFunction create_sample = nullptr;
    MFCreateMemoryBufferFunction create_buffer = nullptr;
    MFCreateMediaTypeFunction create_type = nullptr;
};

const Platform& GetPlatform() {
    static const Platform platform = [] {
        Platform p;
        const HMODULE module = LoadLibraryW(L"mfplat.dll");
        if (module == nullptr) {
            p.error = "mfplat.dll is missing (a Windows edition without the media features?)";
            return p;
        }
        const auto startup = reinterpret_cast<MFStartupFunction>(GetProcAddress(module, "MFStartup"));
        p.create_sample = reinterpret_cast<MFCreateSampleFunction>(GetProcAddress(module, "MFCreateSample"));
        p.create_buffer = reinterpret_cast<MFCreateMemoryBufferFunction>(GetProcAddress(module, "MFCreateMemoryBuffer"));
        p.create_type = reinterpret_cast<MFCreateMediaTypeFunction>(GetProcAddress(module, "MFCreateMediaType"));
        if (startup == nullptr || p.create_sample == nullptr || p.create_buffer == nullptr || p.create_type == nullptr) {
            p.error = "mfplat.dll lacks the functions needed";
            return p;
        }
        const HRESULT hr = startup(MF_VERSION, MFSTARTUP_LITE);
        if (FAILED(hr)) {
            char text[64];
            std::snprintf(text, sizeof(text), "MFStartup failed (0x%08lx)", static_cast<unsigned long>(hr));
            p.error = text;
            return p;
        }
        p.ok = true;
        return p;
    }();
    return platform;
}

std::string Failed(const char* what, HRESULT hr) {
    char text[96];
    std::snprintf(text, sizeof(text), "%s failed (0x%08lx)", what, static_cast<unsigned long>(hr));
    return text;
}

template <class T>
void Drop(T*& object) {
    if (object != nullptr) {
        object->Release();
        object = nullptr;
    }
}

// The decoder's "worker threads" setting (CODECAPI_AVDecNumWorkerThreads).
constexpr GUID kWorkerThreads = {0x9561c3e8, 0xea9e, 0x4435, {0x9b, 0x1e, 0xa9, 0x3e, 0x69, 0x18, 0x94, 0xd8}};
// Its low-latency mode (CODECAPI_AVLowLatencyMode).
constexpr GUID kLowLatency = {0x9c27891a, 0xed7a, 0x40e1, {0x88, 0xe8, 0xb2, 0x27, 0x27, 0xa0, 0x24, 0xee}};
constexpr LONGLONG kPictureTime = 333667; // 1/29.97 s in 100 ns units: only for the samples' order

void JoinCom() {
    thread_local bool joined = false;
    if (!joined) {
        joined = true;
        CoInitializeEx(nullptr, COINIT_MULTITHREADED); // an STA thread stays as it is: fine too
    }
}

} // namespace

struct H264Decoder::State {
    IMFTransform* decoder = nullptr;
    std::deque<IMFSample*> ready;  // finished pictures, oldest first
    std::vector<IMFSample*> spare; // empty output samples to reuse
    IMFSample* shown = nullptr;    // the picture handed out last
    IMFMediaBuffer* shown_buffer = nullptr;
    u32 sample_bytes = 0;
    u32 stride = 0, coded_width = 0, coded_height = 0;
    u32 left = 0, top = 0, width = 0, height = 0;
    LONGLONG time = 0;

    void ReleaseShown() {
        if (shown_buffer != nullptr) {
            shown_buffer->Unlock();
            Drop(shown_buffer);
        }
        Drop(shown); // a sample the decoder has filled is not handed to it again (it refuses it)
    }

    // NV12 out, and what its pictures look like.
    bool ChooseOutput(std::string* error) {
        for (DWORD i = 0;; ++i) {
            IMFMediaType* type = nullptr;
            const HRESULT hr = decoder->GetOutputAvailableType(0, i, &type);
            if (FAILED(hr)) {
                *error = Failed("finding an NV12 output", hr);
                return false;
            }
            GUID subtype{};
            const bool nv12 = SUCCEEDED(type->GetGUID(MF_MT_SUBTYPE, &subtype)) && subtype == MFVideoFormat_NV12;
            const HRESULT set = nv12 ? decoder->SetOutputType(0, type, 0) : E_FAIL;
            Drop(type);
            if (nv12) {
                if (FAILED(set)) {
                    *error = Failed("SetOutputType", set);
                    return false;
                }
                break;
            }
        }
        IMFMediaType* type = nullptr;
        HRESULT hr = decoder->GetOutputCurrentType(0, &type);
        if (FAILED(hr)) {
            *error = Failed("GetOutputCurrentType", hr);
            return false;
        }
        UINT32 w = 0, h = 0;
        MFGetAttributeSize(type, MF_MT_FRAME_SIZE, &w, &h);
        coded_width = w;
        coded_height = h;
        UINT32 stride_value = 0;
        stride = SUCCEEDED(type->GetUINT32(MF_MT_DEFAULT_STRIDE, &stride_value)) && static_cast<INT32>(stride_value) > 0
                     ? stride_value
                     : w;
        MFVideoArea area{};
        UINT32 area_bytes = 0;
        if (SUCCEEDED(type->GetBlob(MF_MT_MINIMUM_DISPLAY_APERTURE, reinterpret_cast<UINT8*>(&area), sizeof(area),
                                    &area_bytes)) ||
            SUCCEEDED(type->GetBlob(MF_MT_GEOMETRIC_APERTURE, reinterpret_cast<UINT8*>(&area), sizeof(area),
                                    &area_bytes))) {
            left = static_cast<u32>(area.OffsetX.value);
            top = static_cast<u32>(area.OffsetY.value);
            width = static_cast<u32>(area.Area.cx);
            height = static_cast<u32>(area.Area.cy);
        } else {
            left = top = 0;
            width = w;
            height = h;
        }
        Drop(type);
        MFT_OUTPUT_STREAM_INFO info{};
        hr = decoder->GetOutputStreamInfo(0, &info);
        if (FAILED(hr)) {
            *error = Failed("GetOutputStreamInfo", hr);
            return false;
        }
        if (info.cbSize != sample_bytes) {
            for (IMFSample*& sample : spare) {
                Drop(sample);
            }
            spare.clear();
            sample_bytes = info.cbSize;
        }
        return true;
    }

    // Every picture the decoder has ready, into `ready`.
    bool Pull(std::string* error) {
        const Platform& platform = GetPlatform();
        for (;;) {
            IMFSample* sample = nullptr;
            if (!spare.empty()) {
                sample = spare.back();
                spare.pop_back();
            } else {
                IMFMediaBuffer* buffer = nullptr;
                HRESULT hr = platform.create_sample(&sample);
                if (SUCCEEDED(hr)) {
                    hr = platform.create_buffer(sample_bytes, &buffer);
                }
                if (SUCCEEDED(hr)) {
                    hr = sample->AddBuffer(buffer);
                }
                Drop(buffer);
                if (FAILED(hr)) {
                    Drop(sample);
                    *error = Failed("making an output sample", hr);
                    return false;
                }
            }
            MFT_OUTPUT_DATA_BUFFER output{};
            output.dwStreamID = 0;
            output.pSample = sample;
            DWORD status = 0;
            const HRESULT hr = decoder->ProcessOutput(0, 1, &output, &status);
            if (output.pEvents != nullptr) {
                output.pEvents->Release();
            }
            if (hr == S_OK) {
                ready.push_back(sample);
                continue;
            }
            spare.push_back(sample);
            if (hr == MF_E_TRANSFORM_NEED_MORE_INPUT) {
                return true;
            }
            if (hr == MF_E_TRANSFORM_STREAM_CHANGE) {
                if (!ChooseOutput(error)) {
                    return false;
                }
                continue;
            }
            char text[160];
            std::snprintf(text, sizeof(text),
                          "ProcessOutput failed (0x%08lx; output samples of %u bytes, %ux%u coded, stride %u, %zu ready)",
                          static_cast<unsigned long>(hr), sample_bytes, coded_width, coded_height, stride, ready.size());
            *error = text;
            return false;
        }
    }
};

H264Decoder::~H264Decoder() {
    Close();
}

bool H264Decoder::Open(u32 width, u32 height, std::string* error) {
    Close();
    const Platform& platform = GetPlatform();
    if (!platform.ok) {
        *error = platform.error;
        return false;
    }
    JoinCom();
    State* s = new State;
    HRESULT hr = CoCreateInstance(CLSID_CMSH264DecoderMFT, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&s->decoder));
    if (FAILED(hr)) {
        *error = Failed("making the Windows H.264 decoder", hr);
        delete s;
        return false;
    }
    state_ = s;
    IMFAttributes* attributes = nullptr;
    if (SUCCEEDED(s->decoder->GetAttributes(&attributes)) && attributes != nullptr) {
        attributes->SetUINT32(kWorkerThreads, height >= 720 ? 4 : 1);
        // Pictures out as soon as they can be shown: otherwise the decoder first fills the whole
        // picture store the level allows (16 at 544x304), so an in-game TV started ~15 pictures
        // late and a stream deleted midway lost its last 15.
        attributes->SetUINT32(kLowLatency, TRUE);
        Drop(attributes);
    }
    IMFMediaType* input = nullptr;
    hr = platform.create_type(&input);
    if (SUCCEEDED(hr)) {
        input->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
        input->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_H264);
        MFSetAttributeSize(input, MF_MT_FRAME_SIZE, width, height);
        MFSetAttributeRatio(input, MF_MT_FRAME_RATE, 30000, 1001);
        MFSetAttributeRatio(input, MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
        input->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_MixedInterlaceOrProgressive);
        hr = s->decoder->SetInputType(0, input, 0);
    }
    Drop(input);
    if (FAILED(hr)) {
        *error = Failed("SetInputType", hr);
        Close();
        return false;
    }
    if (!s->ChooseOutput(error)) {
        Close();
        return false;
    }
    s->decoder->ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0);
    s->decoder->ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0);
    return true;
}

bool H264Decoder::Push(const u8* data, size_t size, std::string* error) {
    State* s = state_;
    if (s == nullptr) {
        *error = "the decoder is not open";
        return false;
    }
    const Platform& platform = GetPlatform();
    IMFSample* sample = nullptr;
    IMFMediaBuffer* buffer = nullptr;
    HRESULT hr = platform.create_sample(&sample);
    if (SUCCEEDED(hr)) {
        hr = platform.create_buffer(static_cast<DWORD>(size), &buffer);
    }
    if (SUCCEEDED(hr)) {
        BYTE* bytes = nullptr;
        hr = buffer->Lock(&bytes, nullptr, nullptr);
        if (SUCCEEDED(hr)) {
            std::memcpy(bytes, data, size);
            buffer->Unlock();
            hr = buffer->SetCurrentLength(static_cast<DWORD>(size));
        }
    }
    if (SUCCEEDED(hr)) {
        hr = sample->AddBuffer(buffer);
    }
    if (SUCCEEDED(hr)) {
        sample->SetSampleTime(s->time);
        sample->SetSampleDuration(kPictureTime);
        s->time += kPictureTime;
        hr = s->decoder->ProcessInput(0, sample, 0);
        if (hr == MF_E_NOTACCEPTING) { // its pictures have to come out first
            if (!s->Pull(error)) {
                Drop(buffer);
                Drop(sample);
                return false;
            }
            hr = s->decoder->ProcessInput(0, sample, 0);
        }
    }
    Drop(buffer);
    Drop(sample);
    if (FAILED(hr)) {
        *error = Failed("ProcessInput", hr);
        return false;
    }
    return s->Pull(error);
}

bool H264Decoder::Drain(std::string* error) {
    State* s = state_;
    if (s == nullptr) {
        return true;
    }
    s->decoder->ProcessMessage(MFT_MESSAGE_NOTIFY_END_OF_STREAM, 0);
    const HRESULT hr = s->decoder->ProcessMessage(MFT_MESSAGE_COMMAND_DRAIN, 0);
    if (FAILED(hr)) {
        *error = Failed("draining", hr);
        return false;
    }
    return s->Pull(error);
}

void H264Decoder::Discard() {
    State* s = state_;
    if (s == nullptr) {
        return;
    }
    s->ReleaseShown();
    s->decoder->ProcessMessage(MFT_MESSAGE_COMMAND_FLUSH, 0);
    for (IMFSample*& sample : s->ready) {
        Drop(sample); // filled: the decoder refuses it as an output sample (see ReleaseShown)
    }
    s->ready.clear();
    s->time = 0;
}

bool H264Decoder::Next(Picture* out) {
    State* s = state_;
    if (s == nullptr) {
        return false;
    }
    s->ReleaseShown();
    if (s->ready.empty()) {
        return false;
    }
    IMFSample* sample = s->ready.front();
    s->ready.pop_front();
    IMFMediaBuffer* buffer = nullptr;
    BYTE* bytes = nullptr;
    DWORD length = 0;
    if (FAILED(sample->ConvertToContiguousBuffer(&buffer)) || FAILED(buffer->Lock(&bytes, nullptr, &length))) {
        Drop(buffer);
        Drop(sample); // filled: not reused (see ReleaseShown)
        return false;
    }
    s->shown = sample;
    s->shown_buffer = buffer;
    const u64 needed = static_cast<u64>(s->stride) * s->coded_height * 3 / 2;
    if (length < needed) {
        s->ReleaseShown();
        return false;
    }
    out->data = bytes;
    out->stride = s->stride;
    out->coded_height = s->coded_height;
    out->left = s->left;
    out->top = s->top;
    out->width = s->width;
    out->height = s->height;
    return true;
}

void H264Decoder::Close() {
    State* s = state_;
    if (s == nullptr) {
        return;
    }
    state_ = nullptr;
    s->ReleaseShown();
    for (IMFSample* sample : s->ready) {
        Drop(sample);
    }
    for (IMFSample* sample : s->spare) {
        Drop(sample);
    }
    if (s->decoder != nullptr) {
        s->decoder->ProcessMessage(MFT_MESSAGE_NOTIFY_END_STREAMING, 0);
        Drop(s->decoder);
    }
    delete s;
}

} // namespace Host
