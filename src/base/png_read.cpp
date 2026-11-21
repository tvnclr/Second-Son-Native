// SPDX-License-Identifier: GPL-3.0-or-later
#include "base/png_read.h"

#include <windows.h>

#include <wincodec.h>

#include <cstdio>

// Pictures are decoded by the Windows Imaging Component (WIC), a COM library of the system: a
// decoder made for the file, its first frame converted to 32-bit RGBA with straight alpha, and the
// pixels copied out.
namespace Png {
namespace {

constexpr UINT kLargestSide = 16384;

// A COM object, released when it goes out of scope.
template <typename T>
struct Held {
    T* object = nullptr;
    Held() = default;
    Held(const Held&) = delete;
    Held& operator=(const Held&) = delete;
    ~Held() {
        if (object != nullptr) {
            object->Release();
        }
    }
};

bool Fail(std::string* error, const char* step, HRESULT result) {
    char text[96];
    std::snprintf(text, sizeof(text), "%s failed (0x%08lx)", step, static_cast<unsigned long>(result));
    *error = text;
    return false;
}

bool Decode(const std::wstring& path, std::vector<u8>* rgba, u32* width, u32* height, std::string* error) {
    Held<IWICImagingFactory> factory;
    HRESULT result = CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                      IID_PPV_ARGS(&factory.object));
    if (FAILED(result)) {
        return Fail(error, "making the imaging factory", result);
    }
    Held<IWICBitmapDecoder> decoder;
    result = factory.object->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ,
                                                       WICDecodeMetadataCacheOnDemand, &decoder.object);
    if (FAILED(result)) {
        return Fail(error, "opening the file", result);
    }
    Held<IWICBitmapFrameDecode> frame;
    result = decoder.object->GetFrame(0, &frame.object);
    if (FAILED(result)) {
        return Fail(error, "reading its first frame", result);
    }
    Held<IWICFormatConverter> converter;
    result = factory.object->CreateFormatConverter(&converter.object);
    if (SUCCEEDED(result)) {
        result = converter.object->Initialize(frame.object, GUID_WICPixelFormat32bppRGBA, WICBitmapDitherTypeNone,
                                              nullptr, 0.0, WICBitmapPaletteTypeCustom);
    }
    if (FAILED(result)) {
        return Fail(error, "converting it to RGBA", result);
    }
    UINT w = 0, h = 0;
    result = converter.object->GetSize(&w, &h);
    if (FAILED(result) || w == 0 || h == 0 || w > kLargestSide || h > kLargestSide) {
        *error = "no usable size";
        return false;
    }
    rgba->resize(4ull * w * h);
    result = converter.object->CopyPixels(nullptr, 4 * w, static_cast<UINT>(rgba->size()), rgba->data());
    if (FAILED(result)) {
        return Fail(error, "reading the pixels", result);
    }
    *width = w;
    *height = h;
    return true;
}

} // namespace

bool Read(const std::wstring& path, std::vector<u8>* rgba, u32* width, u32* height, std::string* error) {
    // This thread joins COM for the read (a thread already in it, in either mode, stays as it is).
    const HRESULT joined = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    const bool read = Decode(path, rgba, width, height, error);
    if (SUCCEEDED(joined)) {
        CoUninitialize();
    }
    return read;
}

} // namespace Png
