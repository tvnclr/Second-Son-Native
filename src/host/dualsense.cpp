// SPDX-License-Identifier: GPL-3.0-or-later
// A DualSense read directly as the HID device it is (USB or Bluetooth), on a thread of its own
// that waits for its reports. Facts used (the controller's public report format):
//   - USB input report 0x01, Bluetooth full report 0x31 (one more byte in front); over Bluetooth
//     the controller sends a short report until feature report 0x05 has been read once.
//   - From the first data byte: left x, left y, right x, right y, L2, R2, a counter, then three
//     bytes of buttons: d-pad direction in the low 4 bits (0 up, clockwise, 8 none), square 0x10,
//     cross 0x20, circle 0x40, triangle 0x80; L1 0x01, R1 0x02, L2 0x04, R2 0x08, create 0x10,
//     options 0x20, L3 0x40, R3 0x80; PS 0x01, touch pad click 0x02.
//   - Motors: USB output report 0x02 of 48 bytes, Bluetooth report 0x31 of 78 bytes (then a
//     sequence byte, a tag 0x10, and a CRC-32 at the end over the byte 0xA2 and the report); in
//     the part common to both, flags 0x03 (motors as a classic rumble), then the right (light)
//     and the left (strong) motor.
#include "host/dualsense.h"

#include <windows.h>

#include <hidsdi.h>
#include <setupapi.h>

#include <atomic>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

#include "base/log.h"

namespace Host::DualSense {
namespace {

constexpr char kChannel[] = "host.dualsense";
constexpr USHORT kSony = 0x054C;
constexpr USHORT kDualSense = 0x0CE6, kDualSenseEdge = 0x0DF2;

struct Shared {
    std::mutex lock;
    bool started = false;
    bool connected = false;
    Reading latest;
    HANDLE device = INVALID_HANDLE_VALUE;
    HANDLE motors = INVALID_HANDLE_VALUE; // a second handle, for writing (see Rumble)
    std::wstring path;
    bool bluetooth = false;
    u8 sequence = 0;
    u8 large = 0, small = 0; // what the motors were last told
};

u32 Crc32(u8 seed, const u8* data, size_t size) {
    u32 crc = 0xFFFFFFFFu;
    const auto add = [&](u8 byte) {
        crc ^= byte;
        for (int k = 0; k < 8; ++k) {
            crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1)));
        }
    };
    add(seed);
    for (size_t i = 0; i < size; ++i) {
        add(data[i]);
    }
    return ~crc;
}

Shared& GetShared() {
    static Shared shared;
    return shared;
}

// The first DualSense among the HID devices, opened for reading; INVALID_HANDLE_VALUE if none.
HANDLE Find(USHORT* product, std::wstring* path) {
    GUID hid;
    HidD_GetHidGuid(&hid);
    const HDEVINFO set = SetupDiGetClassDevsW(&hid, nullptr, nullptr, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (set == INVALID_HANDLE_VALUE) {
        return INVALID_HANDLE_VALUE;
    }
    HANDLE found = INVALID_HANDLE_VALUE;
    SP_DEVICE_INTERFACE_DATA item{sizeof(item)};
    for (DWORD n = 0; found == INVALID_HANDLE_VALUE && SetupDiEnumDeviceInterfaces(set, nullptr, &hid, n, &item); ++n) {
        DWORD bytes = 0;
        SetupDiGetDeviceInterfaceDetailW(set, &item, nullptr, 0, &bytes, nullptr);
        std::vector<u8> storage(bytes + sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W));
        auto* detail = reinterpret_cast<SP_DEVICE_INTERFACE_DETAIL_DATA_W*>(storage.data());
        detail->cbSize = sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W);
        if (!SetupDiGetDeviceInterfaceDetailW(set, &item, detail, bytes, nullptr, nullptr)) {
            continue;
        }
        const HANDLE device = CreateFileW(detail->DevicePath, GENERIC_READ | GENERIC_WRITE,
                                          FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
        if (device == INVALID_HANDLE_VALUE) {
            continue;
        }
        HIDD_ATTRIBUTES attributes{sizeof(attributes)};
        if (HidD_GetAttributes(device, &attributes) && attributes.VendorID == kSony &&
            (attributes.ProductID == kDualSense || attributes.ProductID == kDualSenseEdge)) {
            *product = attributes.ProductID;
            *path = detail->DevicePath;
            found = device;
        } else {
            CloseHandle(device);
        }
    }
    SetupDiDestroyDeviceInfoList(set);
    return found;
}

bool Parse(const u8* report, DWORD length, Reading* out) {
    const u8* d = nullptr;
    if (report[0] == 0x01 && length >= 11 + 1 && length >= 64) {
        d = report + 1; // USB
    } else if (report[0] == 0x31 && length >= 12) {
        d = report + 2; // Bluetooth, full report
    } else {
        return false; // the short Bluetooth report, until the full ones start
    }
    Reading r;
    r.left_x = d[0];
    r.left_y = d[1];
    r.right_x = d[2];
    r.right_y = d[3];
    r.l2 = d[4];
    r.r2 = d[5];
    const u8 b0 = d[7], b1 = d[8], b2 = d[9];
    constexpr u32 kHat[8] = {0x10, 0x10 | 0x20, 0x20, 0x20 | 0x40, 0x40, 0x40 | 0x80, 0x80, 0x80 | 0x10};
    if ((b0 & 0xF) < 8) {
        r.buttons |= kHat[b0 & 0xF];
    }
    r.buttons |= (b0 & 0x10 ? 0x8000u : 0) | (b0 & 0x20 ? 0x4000u : 0) | (b0 & 0x40 ? 0x2000u : 0) |
                 (b0 & 0x80 ? 0x1000u : 0);
    r.buttons |= (b1 & 0x01 ? 0x400u : 0) | (b1 & 0x02 ? 0x800u : 0) | (b1 & 0x04 ? 0x100u : 0) |
                 (b1 & 0x08 ? 0x200u : 0) | (b1 & 0x20 ? 0x8u : 0) | (b1 & 0x40 ? 0x2u : 0) | (b1 & 0x80 ? 0x4u : 0);
    r.buttons |= b2 & 0x02 ? 0x100000u : 0;
    *out = r;
    return true;
}

DWORD WINAPI Reader(void*) {
    SetThreadDescription(GetCurrentThread(), L"dualsense");
    Shared& shared = GetShared();
    for (;;) {
        USHORT product = 0;
        std::wstring path;
        const HANDLE device = Find(&product, &path);
        if (device == INVALID_HANDLE_VALUE) {
            Sleep(3000);
            continue;
        }
        // Over Bluetooth, reading the calibration feature report turns the full reports on.
        u8 feature[64] = {0x05};
        HidD_GetFeature(device, feature, 41);
        PHIDP_PREPARSED_DATA parsed = nullptr;
        HIDP_CAPS caps{};
        if (HidD_GetPreparsedData(device, &parsed)) {
            HidP_GetCaps(parsed, &caps);
            HidD_FreePreparsedData(parsed);
        }
        LOG_INFO(kChannel, "a DualSense%s is used as the PS4 controller (reports of %u bytes)",
                 product == kDualSenseEdge ? " Edge" : "", caps.InputReportByteLength);
        std::vector<u8> report(caps.InputReportByteLength > 0 ? caps.InputReportByteLength : 128);
        {
            std::lock_guard guard(shared.lock);
            shared.device = device;
            shared.path = path;
            shared.bluetooth = caps.InputReportByteLength > 64;
        }
        for (;;) {
            DWORD length = 0;
            if (!ReadFile(device, report.data(), static_cast<DWORD>(report.size()), &length, nullptr)) {
                break;
            }
            Reading reading;
            if (Parse(report.data(), length, &reading)) {
                std::lock_guard guard(shared.lock);
                shared.latest = reading;
                shared.connected = true;
            }
        }
        {
            std::lock_guard guard(shared.lock);
            shared.connected = false;
            shared.device = INVALID_HANDLE_VALUE;
            if (shared.motors != INVALID_HANDLE_VALUE) {
                CloseHandle(shared.motors);
                shared.motors = INVALID_HANDLE_VALUE;
            }
        }
        LOG_INFO(kChannel, "the DualSense went away");
        CloseHandle(device);
        Sleep(1000);
    }
}

} // namespace

void Rumble(u8 large, u8 small) {
    Shared& shared = GetShared();
    std::lock_guard guard(shared.lock);
    if (shared.device == INVALID_HANDLE_VALUE || (large == shared.large && small == shared.small)) {
        return;
    }
    shared.large = large;
    shared.small = small;
    u8 report[78] = {};
    DWORD size = 48;
    u8* common = report + 1;
    if (shared.bluetooth) {
        report[0] = 0x31;
        report[1] = static_cast<u8>(shared.sequence << 4);
        shared.sequence = static_cast<u8>((shared.sequence + 1) & 0xF);
        report[2] = 0x10;
        common = report + 3;
        size = 78;
    } else {
        report[0] = 0x02;
    }
    common[0] = 0x03; // the motors, as a classic rumble
    common[2] = small;
    common[3] = large;
    if (shared.bluetooth) {
        const u32 crc = Crc32(0xA2, report, 74);
        std::memcpy(report + 74, &crc, 4);
    }
    // A handle of its own: on the reader's synchronous handle the write would wait for its read.
    if (shared.motors == INVALID_HANDLE_VALUE) {
        shared.motors = CreateFileW(shared.path.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                                    OPEN_EXISTING, 0, nullptr);
    }
    DWORD written = 0;
    if (shared.motors != INVALID_HANDLE_VALUE) {
        WriteFile(shared.motors, report, size, &written, nullptr);
    }
}

bool Read(Reading* out) {
    Shared& shared = GetShared();
    std::lock_guard guard(shared.lock);
    if (!shared.started) {
        shared.started = true;
        CloseHandle(CreateThread(nullptr, 0, &Reader, nullptr, 0, nullptr));
    }
    if (!shared.connected) {
        return false;
    }
    *out = shared.latest;
    return true;
}

} // namespace Host::DualSense
