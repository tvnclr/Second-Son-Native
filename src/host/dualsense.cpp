// SPDX-License-Identifier: GPL-3.0-or-later
// A DualSense read directly as the HID device it is (USB or Bluetooth), on a thread of its own
// that waits for its reports. Facts used (the controller's public report format):
//   - USB input report 0x01, Bluetooth full report 0x31 (one more byte in front); over Bluetooth
//     the controller sends a short report until feature report 0x05 has been read once.
//   - From the first data byte: left x, left y, right x, right y, L2, R2, a counter, then three
//     bytes of buttons: d-pad direction in the low 4 bits (0 up, clockwise, 8 none), square 0x10,
//     cross 0x20, circle 0x40, triangle 0x80; L1 0x01, R1 0x02, L2 0x04, R2 0x08, create 0x10,
//     options 0x20, L3 0x40, R3 0x80; PS 0x01, touch pad click 0x02.
#include "host/dualsense.h"

#include <windows.h>

#include <hidsdi.h>
#include <setupapi.h>

#include <atomic>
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
};

Shared& GetShared() {
    static Shared shared;
    return shared;
}

// The first DualSense among the HID devices, opened for reading; INVALID_HANDLE_VALUE if none.
HANDLE Find(USHORT* product) {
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
        const HANDLE device = Find(&product);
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
        }
        LOG_INFO(kChannel, "the DualSense went away");
        CloseHandle(device);
        Sleep(1000);
    }
}

} // namespace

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
