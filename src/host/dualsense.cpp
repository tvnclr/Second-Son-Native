// SPDX-License-Identifier: GPL-3.0-or-later
// A Sony controller read directly as the HID device it is (USB or Bluetooth), on a thread of its
// own that waits for its reports. Facts used (the controllers' public report formats):
//   - DualSense: USB input report 0x01, Bluetooth full report 0x31 (one more byte in front); over
//     Bluetooth the controller sends a short report until feature report 0x05 has been read once.
//     From the first data byte: left x, left y, right x, right y, L2, R2, a counter, three bytes of
//     buttons, four more, then the gyro (3 x int16) at 15 and the accelerometer (3 x int16) at 21.
//   - DualShock 4: USB input report 0x01 (64 bytes), Bluetooth 0x11 (two more bytes in front; it
//     comes once a calibration feature report has been read). From the first data byte: the
//     sticks, three bytes of buttons, L2, R2, a timestamp, the temperature, then the gyro at 12
//     and the accelerometer at 18.
//   - Buttons, the same bits on both: d-pad direction in the low 4 bits (0 up, clockwise, 8 none),
//     square 0x10, cross 0x20, circle 0x40, triangle 0x80; L1 0x01, R1 0x02, L2 0x04, R2 0x08,
//     create/share 0x10, options 0x20, L3 0x40, R3 0x80; PS 0x01, touch pad click 0x02.
//   - Touch pad (both): two points of 4 bytes, the DualSense's at 32, the DualShock 4's at 34 (after
//     a count of touch reports and a timestamp): a byte whose bit 7 is set while no finger is down
//     and whose low 7 bits number the touch, then x in 12 bits and y in 12 bits, low bits first
//     (x 0..1919; y 0..1079 on the DualSense, 0..942 on the DualShock 4).
//   - Sensors (both): 16 counts per degree a second (±2000) and 8192 per g (±4 g); x to
//     the right, y up, z towards the player; flat on a table the accelerometer reads +1 g on y.
//   - Motors: DualSense USB output report 0x02 of 48 bytes, Bluetooth 0x31 of 78 bytes (then a
//     sequence byte, a tag 0x10, and a CRC-32 at the end over the byte 0xA2 and the report); in
//     the part common to both, flags 0x03 (motors as a classic rumble), then the right (light)
//     and the left (strong) motor. DualShock 4: USB report 0x05 of 32 bytes, Bluetooth 0x11 of 78
//     (then 0xC0, 0x00 and the same CRC); in the common part, flag 0x01 (motors), two bytes, then
//     the right and the left motor.
//   - Light bar: DualShock 4 flag 0x02, the colour 3 bytes after the motors (common part 5..7).
//     DualSense: flag 0x04 in the second byte, the colour at 44..46; over Bluetooth it first plays an
//     animation of its own, which a "release the lights" flag (0x08 there) and the light bar setup
//     (flag 0x02 in byte 38, value 0x02 in byte 41) end.
#include "host/dualsense.h"

#include <windows.h>

#include <hidsdi.h>
#include <setupapi.h>

#include <atomic>
#include <cmath>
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
constexpr USHORT kDualShock4 = 0x05C4, kDualShock4v2 = 0x09CC, kDualShock4Adapter = 0x0BA0;
constexpr float kRadiansPerCount = 3.14159265f / 180.0f / 16.0f; // ±2000 degrees a second
constexpr float kMetresPerCount = 9.81f / 8192.0f;                  // ±4 g

// A controller that speaks the Nintendo Switch Pro Controller's language (the Pro Controller, and
// the many Xbox-shaped controllers with a "Switch mode": GuliKit, 8BitDo and others). In their Xbox
// mode these send no motion at all (that protocol has no place for it); in Switch mode they do.
// Facts of the protocol from the public descriptions of it (dekuNukem's notes, the Linux kernel's
// hid-nintendo documentation): input report 0x30 carries the buttons, two 12-bit sticks and three
// samples of the motion sensor; it starts after subcommand 0x03 (report mode 0x30) and the sensor
// after subcommand 0x40, both sent in output report 0x01.
float Signed16(const u8* at);
constexpr USHORT kNintendo = 0x057E, kSwitchPro = 0x2009;
// Nintendo's own step for a controller whose calibration was not read: 936 / 13371 degrees a
// second (the sensor's nominal 0.06103 read 13% low: review of 26/11/2026).
constexpr float kSwitchRadiansPerCount = 936.0f / 13371.0f * 3.14159265f / 180.0f;
constexpr float kSwitchMetresPerCount = 0.000244f * 9.81f;                 // the sensor at 8 g

// One subcommand to a Switch-mode controller (`packet`: its running number, 0..15).
void SwitchCommand(HANDLE device, u32 output_bytes, u8* packet, u8 command, u8 argument) {
    u8 report[64] = {};
    report[0] = 0x01;
    report[1] = static_cast<u8>((*packet)++ & 0x0F);
    const u8 still[8] = {0x00, 0x01, 0x40, 0x40, 0x00, 0x01, 0x40, 0x40}; // both motors at rest
    std::memcpy(report + 2, still, sizeof(still));
    report[10] = command;
    report[11] = argument;
    DWORD written = 0;
    const DWORD size = output_bytes >= 12 && output_bytes <= sizeof(report) ? output_bytes : 49;
    WriteFile(device, report, size, &written, nullptr);
    Sleep(60); // its answer comes as an input report; the next command waits for it
}

// A Switch-mode report 0x30 into `out`, `gyro` and `accel`, as Parse does. The buttons go by
// where they are, not by their letters (the bottom one is the PS4's cross); the triggers are
// buttons there, fully pressed or not; Minus is the touch pad's click, Plus is Options.
bool ParseSwitch(const u8* d, DWORD length, Reading* out, float gyro[3], float accel[3]) {
    if (d[0] != 0x30 || length < 49) {
        return false; // the short reports, until the full ones start
    }
    Reading r;
    const u8 right = d[3], shared = d[4], left = d[5];
    r.buttons |= (right & 0x01 ? 0x8000u : 0) | (right & 0x02 ? 0x1000u : 0) | (right & 0x04 ? 0x4000u : 0) |
                 (right & 0x08 ? 0x2000u : 0) | (right & 0x40 ? 0x800u : 0) | (right & 0x80 ? 0x200u : 0);
    r.buttons |= (shared & 0x01 ? 0x100000u : 0) | (shared & 0x02 ? 0x8u : 0) | (shared & 0x04 ? 0x4u : 0) |
                 (shared & 0x08 ? 0x2u : 0) | (shared & 0x20 ? 0x100000u : 0);
    r.buttons |= (left & 0x01 ? 0x40u : 0) | (left & 0x02 ? 0x10u : 0) | (left & 0x04 ? 0x20u : 0) |
                 (left & 0x08 ? 0x80u : 0) | (left & 0x40 ? 0x400u : 0) | (left & 0x80 ? 0x100u : 0);
    r.l2 = (left & 0x80) != 0 ? 0xFF : 0;
    r.r2 = (right & 0x80) != 0 ? 0xFF : 0;
    // The sticks: 12 bits each way, at rest near 2048, about 1400 to either side (no two
    // controllers alike: a small rest zone, and the ends reached a little early).
    const auto axis = [](u32 value, bool flip) -> u8 {
        float part = (static_cast<float>(value) - 2048.0f) / 1300.0f;
        part = flip ? -part : part;
        part = std::fabs(part) < 0.08f ? 0.0f : part;
        const float scaled = 128.0f + 127.0f * (part < -1.0f ? -1.0f : part > 1.0f ? 1.0f : part);
        return static_cast<u8>(scaled);
    };
    r.left_x = axis(d[6] | ((d[7] & 0x0Fu) << 8), false);
    r.left_y = axis((d[7] >> 4) | (static_cast<u32>(d[8]) << 4), true); // up is the larger number there
    r.right_x = axis(d[9] | ((d[10] & 0x0Fu) << 8), false);
    r.right_y = axis((d[10] >> 4) | (static_cast<u32>(d[11]) << 4), true);
    // Three samples of the sensor, 5 ms apart: their mean. Its axes are x towards the triggers, y
    // to the left, z out of the face; the PS4's are x to the right, y out of the face, z towards
    // the player.
    float a[3] = {}, g[3] = {};
    for (u32 sample = 0; sample < 3; ++sample) {
        const u8* at = d + 13 + 12 * sample;
        for (u32 i = 0; i < 3; ++i) {
            a[i] += Signed16(at + 2 * i) / 3.0f;
            g[i] += Signed16(at + 6 + 2 * i) / 3.0f;
        }
    }
    accel[0] = -a[1] * kSwitchMetresPerCount;
    accel[1] = a[2] * kSwitchMetresPerCount;
    accel[2] = -a[0] * kSwitchMetresPerCount;
    gyro[0] = -g[1] * kSwitchRadiansPerCount;
    gyro[1] = g[2] * kSwitchRadiansPerCount;
    gyro[2] = -g[0] * kSwitchRadiansPerCount;
    *out = r;
    return true;
}

bool IsDualShock4(USHORT product) {
    return product == kDualShock4 || product == kDualShock4v2 || product == kDualShock4Adapter;
}

struct Shared {
    std::mutex lock;
    bool started = false;
    bool connected = false;
    Reading latest;
    HANDLE device = INVALID_HANDLE_VALUE;
    HANDLE motors = INVALID_HANDLE_VALUE; // a second handle, for writing (see Rumble)
    std::wstring path;
    bool bluetooth = false;
    bool dualshock4 = false;
    bool nintendo = false; // a Switch-mode controller: no motors or light through Send
    u8 sequence = 0;
    u8 large = 0, small = 0; // what the motors were last told
    bool coloured = false;   // the game has asked for a light bar colour
    u8 colour[3] = {};
    bool released = false;   // the DualSense's own light animation was ended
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

// The first Sony controller among the HID devices, opened for reading; INVALID_HANDLE_VALUE if none.
HANDLE Find(USHORT* product, std::wstring* path) {
    GUID hid;
    HidD_GetHidGuid(&hid);
    const HDEVINFO set = SetupDiGetClassDevsW(&hid, nullptr, nullptr, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (set == INVALID_HANDLE_VALUE) {
        return INVALID_HANDLE_VALUE;
    }
    // A Sony controller wins over one in Switch mode whatever the order Windows lists them in: the
    // Switch-mode reader holds its device also when it never sends a report (review of 26/11/2026).
    HANDLE found = INVALID_HANDLE_VALUE, second = INVALID_HANDLE_VALUE;
    USHORT second_product = 0;
    std::wstring second_path;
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
        const bool known = HidD_GetAttributes(device, &attributes);
        if (known && attributes.VendorID == kSony &&
            (attributes.ProductID == kDualSense || attributes.ProductID == kDualSenseEdge ||
             IsDualShock4(attributes.ProductID))) {
            *product = attributes.ProductID;
            *path = detail->DevicePath;
            found = device;
        } else if (known && attributes.VendorID == kNintendo && attributes.ProductID == kSwitchPro &&
                   second == INVALID_HANDLE_VALUE) {
            second_product = attributes.ProductID;
            second_path = detail->DevicePath;
            second = device;
        } else {
            CloseHandle(device);
        }
    }
    SetupDiDestroyDeviceInfoList(set);
    if (found != INVALID_HANDLE_VALUE) {
        if (second != INVALID_HANDLE_VALUE) {
            CloseHandle(second);
        }
        return found;
    }
    if (second != INVALID_HANDLE_VALUE) {
        *product = second_product;
        *path = second_path;
    }
    return second;
}

float Signed16(const u8* at) {
    return static_cast<float>(static_cast<s16>(static_cast<u16>(at[0] | (at[1] << 8))));
}

// One report: the buttons, sticks and triggers into `out`, the raw sensors into `gyro` (radians a
// second) and `accel` (m/s²). False for a report that is not a full input report.
bool Parse(bool dualshock4, const u8* report, DWORD length, Reading* out, float gyro[3], float accel[3]) {
    const u8* d = nullptr;
    u32 buttons_at = 0, triggers_at = 0, gyro_at = 0;
    if (dualshock4) {
        if (report[0] == 0x01 && length >= 64) {
            d = report + 1; // USB
        } else if (report[0] == 0x11 && length >= 78) {
            d = report + 3; // Bluetooth, full report
        } else {
            return false; // the short Bluetooth report, until the full ones start
        }
        buttons_at = 4;
        triggers_at = 7;
        gyro_at = 12;
    } else {
        if (report[0] == 0x01 && length >= 64) {
            d = report + 1; // USB
        } else if (report[0] == 0x31 && length >= 42) {
            d = report + 2; // Bluetooth, full report
        } else {
            return false;
        }
        buttons_at = 7;
        triggers_at = 4;
        gyro_at = 15;
    }
    Reading r;
    r.left_x = d[0];
    r.left_y = d[1];
    r.right_x = d[2];
    r.right_y = d[3];
    r.l2 = d[triggers_at];
    r.r2 = d[triggers_at + 1];
    const u8 b0 = d[buttons_at], b1 = d[buttons_at + 1], b2 = d[buttons_at + 2];
    constexpr u32 kHat[8] = {0x10, 0x10 | 0x20, 0x20, 0x20 | 0x40, 0x40, 0x40 | 0x80, 0x80, 0x80 | 0x10};
    if ((b0 & 0xF) < 8) {
        r.buttons |= kHat[b0 & 0xF];
    }
    r.buttons |= (b0 & 0x10 ? 0x8000u : 0) | (b0 & 0x20 ? 0x4000u : 0) | (b0 & 0x40 ? 0x2000u : 0) |
                 (b0 & 0x80 ? 0x1000u : 0);
    r.buttons |= (b1 & 0x01 ? 0x400u : 0) | (b1 & 0x02 ? 0x800u : 0) | (b1 & 0x04 ? 0x100u : 0) |
                 (b1 & 0x08 ? 0x200u : 0) | (b1 & 0x20 ? 0x8u : 0) | (b1 & 0x40 ? 0x2u : 0) | (b1 & 0x80 ? 0x4u : 0);
    r.buttons |= b2 & 0x02 ? 0x100000u : 0;
    for (u32 i = 0; i < 3; ++i) {
        gyro[i] = Signed16(d + gyro_at + 2 * i) * kRadiansPerCount;
        accel[i] = Signed16(d + gyro_at + 6 + 2 * i) * kMetresPerCount;
    }
    const u8* points = d + (dualshock4 ? 34 : 32);
    for (u32 i = 0; i < 2; ++i) {
        const u8* point = points + 4 * i;
        if ((point[0] & 0x80) != 0) {
            continue; // no finger
        }
        Reading::Finger& f = r.finger[r.fingers++];
        f.id = point[0] & 0x7F;
        const u32 x = point[1] | ((point[2] & 0x0F) << 8);
        u32 y = (point[2] >> 4) | (point[3] << 4);
        if (!dualshock4) {
            y = y * 943 / 1080; // the DualSense's taller grid onto the DualShock 4's
        }
        f.x = static_cast<u16>(x > 1919 ? 1919 : x);
        f.y = static_cast<u16>(y > 942 ? 942 : y);
    }
    *out = r;
    return true;
}

// Where the controller points, from its sensors: the gyro turns the estimate, the accelerometer
// pulls it slowly back towards what gravity says is up (while the controller feels about 1 g), and
// the gyro's own drift is learned while the controller is still. The quaternion (x, y, z, w) turns
// the controller's frame into the world's; the identity is lying flat.
struct Fusion {
    float q[4] = {0.0f, 0.0f, 0.0f, 1.0f};
    float bias[3] = {};
    bool started = false;
};

void Normalize(float q[4]) {
    const float n = std::sqrt(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]);
    if (n > 0.0f) {
        for (u32 i = 0; i < 4; ++i) {
            q[i] /= n;
        }
    }
}

void Fuse(Fusion& f, const float gyro[3], const float accel[3], float dt, float rate[3]) {
    const float a = std::sqrt(accel[0] * accel[0] + accel[1] * accel[1] + accel[2] * accel[2]);
    if (!f.started) {
        f.started = true;
        if (a > 1.0f) { // the turn that brings the measured up onto the world's up, no yaw
            const float u[3] = {accel[0] / a, accel[1] / a, accel[2] / a};
            f.q[0] = -u[2]; // axis u x (0, 1, 0) = (-u.z, 0, u.x), and 1 + u . (0, 1, 0)
            f.q[1] = 0.0f;
            f.q[2] = u[0];
            f.q[3] = 1.0f + u[1];
            if (f.q[3] < 1e-4f) {
                f.q[0] = 1.0f; // upside down: half a turn about x
                f.q[2] = 0.0f;
                f.q[3] = 0.0f;
            }
            Normalize(f.q);
        }
    }
    float w[3] = {gyro[0] - f.bias[0], gyro[1] - f.bias[1], gyro[2] - f.bias[2]};
    const float spin = std::sqrt(w[0] * w[0] + w[1] * w[1] + w[2] * w[2]);
    const bool steady = std::fabs(a - 9.81f) < 0.6f;
    if (steady && spin < 0.05f) { // still: what the gyro reads now is its drift
        for (u32 i = 0; i < 3; ++i) {
            f.bias[i] += 0.01f * (gyro[i] - f.bias[i]);
        }
    }
    for (u32 i = 0; i < 3; ++i) {
        rate[i] = w[i];
    }
    if (steady) { // gravity's direction corrects the tilt (not the heading)
        const float* q = f.q;
        const float v[3] = {2.0f * (q[0] * q[1] + q[3] * q[2]), 1.0f - 2.0f * (q[0] * q[0] + q[2] * q[2]),
                            2.0f * (q[1] * q[2] - q[3] * q[0])}; // up, as the estimate sees it from the controller
        const float u[3] = {accel[0] / a, accel[1] / a, accel[2] / a};
        constexpr float kPull = 1.0f;
        w[0] += kPull * (u[1] * v[2] - u[2] * v[1]);
        w[1] += kPull * (u[2] * v[0] - u[0] * v[2]);
        w[2] += kPull * (u[0] * v[1] - u[1] * v[0]);
    }
    // q <- q * (1, w dt / 2): the turn in the controller's own frame.
    const float h[3] = {0.5f * w[0] * dt, 0.5f * w[1] * dt, 0.5f * w[2] * dt};
    float* q = f.q;
    const float x = q[0], y = q[1], z = q[2], s = q[3];
    q[0] = x + s * h[0] + y * h[2] - z * h[1];
    q[1] = y + s * h[1] + z * h[0] - x * h[2];
    q[2] = z + s * h[2] + x * h[1] - y * h[0];
    q[3] = s - x * h[0] - y * h[1] - z * h[2];
    Normalize(q);
}

DWORD WINAPI Reader(void*) {
    SetThreadDescription(GetCurrentThread(), L"dualsense");
    Shared& shared = GetShared();
    LARGE_INTEGER frequency;
    QueryPerformanceFrequency(&frequency);
    for (;;) {
        USHORT product = 0;
        std::wstring path;
        const HANDLE device = Find(&product, &path);
        if (device == INVALID_HANDLE_VALUE) {
            Sleep(3000);
            continue;
        }
        const bool dualshock4 = IsDualShock4(product);
        const bool nintendo = product == kSwitchPro;
        PHIDP_PREPARSED_DATA parsed = nullptr;
        HIDP_CAPS caps{};
        if (HidD_GetPreparsedData(device, &parsed)) {
            HidP_GetCaps(parsed, &caps);
            HidD_FreePreparsedData(parsed);
        }
        if (nintendo) { // the sensor on, then the full reports
            u8 packet = 0;
            SwitchCommand(device, caps.OutputReportByteLength, &packet, 0x40, 0x01);
            SwitchCommand(device, caps.OutputReportByteLength, &packet, 0x03, 0x30);
        } else {
            // Over Bluetooth, reading a calibration feature report turns the full reports on
            // (DualSense and DualShock 4: 0x05; a DualShock 4 by USB has its own, 0x02).
            u8 feature[64] = {0x05};
            HidD_GetFeature(device, feature, 41);
            if (dualshock4) {
                u8 usb_feature[64] = {0x02};
                HidD_GetFeature(device, usb_feature, 37);
            }
        }
        const bool bluetooth = caps.InputReportByteLength > 64;
        LOG_INFO(kChannel, "a %s (%s) is used as the PS4 controller, its motion sensor too (reports of %u bytes)",
                 nintendo     ? "controller in Switch mode"
                 : dualshock4 ? "DualShock 4"
                              : product == kDualSenseEdge ? "DualSense Edge" : "DualSense",
                 nintendo ? "the Pro Controller's protocol" : bluetooth ? "Bluetooth" : "USB", caps.InputReportByteLength);
        std::vector<u8> report(caps.InputReportByteLength > 0 ? caps.InputReportByteLength : 128);
        {
            std::lock_guard guard(shared.lock);
            shared.device = device;
            shared.path = path;
            shared.bluetooth = bluetooth;
            shared.dualshock4 = dualshock4;
            shared.nintendo = nintendo;
            shared.large = shared.small = 0;
            shared.released = false;
        }
        Fusion fusion;
        LARGE_INTEGER last{};
        for (;;) {
            DWORD length = 0;
            if (!ReadFile(device, report.data(), static_cast<DWORD>(report.size()), &length, nullptr)) {
                break;
            }
            Reading reading;
            float gyro[3], accel[3];
            if (!(nintendo ? ParseSwitch(report.data(), length, &reading, gyro, accel)
                           : Parse(dualshock4, report.data(), length, &reading, gyro, accel))) {
                continue;
            }
            if (nintendo) { // once, two seconds in: what the sensor says, to check its axes (flat: about +9.8 on y)
                static u32 reports = 0;
                if (++reports == 400) {
                    LOG_INFO(kChannel, "Switch-mode sensor: acceleration %.1f %.1f %.1f m/s2 (x right, y out of the face, z "
                                       "towards the player), turning %.2f %.2f %.2f rad/s",
                             accel[0], accel[1], accel[2], gyro[0], gyro[1], gyro[2]);
                }
            }
            LARGE_INTEGER now;
            QueryPerformanceCounter(&now);
            float dt = last.QuadPart != 0 ? static_cast<float>(now.QuadPart - last.QuadPart) /
                                                static_cast<float>(frequency.QuadPart)
                                          : 0.0f;
            dt = dt > 0.05f ? 0.05f : dt;
            last = now;
            float rate[3];
            Fuse(fusion, gyro, accel, dt, rate);
            reading.motion = true;
            std::memcpy(reading.orientation, fusion.q, sizeof(fusion.q));
            std::memcpy(reading.acceleration, accel, sizeof(reading.acceleration));
            std::memcpy(reading.angular_velocity, rate, sizeof(reading.angular_velocity));
            std::lock_guard guard(shared.lock);
            shared.latest = reading;
            shared.connected = true;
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
        LOG_INFO(kChannel, "the controller went away");
        CloseHandle(device);
        Sleep(1000);
    }
}

} // namespace

namespace {

// The motors and the light bar as they should be now, in one output report (the lock held).
void Send(Shared& shared) {
    if (shared.device == INVALID_HANDLE_VALUE || shared.nintendo) {
        return; // a Switch-mode controller's motors have another language: not driven yet
    }
    const u8 large = shared.large, small = shared.small;
    u8 report[78] = {};
    DWORD size = 0;
    if (shared.dualshock4) {
        u8* common = report + 1;
        if (shared.bluetooth) {
            report[0] = 0x11;
            report[1] = 0xC0; // the report is HID and carries a CRC
            common = report + 3;
            size = 78;
        } else {
            report[0] = 0x05;
            size = 32;
        }
        common[0] = shared.coloured ? 0x03 : 0x01; // the motors, and the light bar once the game chose one
        common[3] = small;
        common[4] = large;
        common[5] = shared.colour[0];
        common[6] = shared.colour[1];
        common[7] = shared.colour[2];
    } else {
        u8* common = report + 1;
        size = 48;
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
        if (shared.coloured) {
            common[1] = 0x04; // the light bar
            if (!shared.released) { // first end the controller's own animation
                shared.released = true;
                common[1] |= 0x08;
                common[38] = 0x02;
                common[41] = 0x02;
            }
            common[44] = shared.colour[0];
            common[45] = shared.colour[1];
            common[46] = shared.colour[2];
        }
    }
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

} // namespace

void Rumble(u8 large, u8 small) {
    Shared& shared = GetShared();
    std::lock_guard guard(shared.lock);
    if (large == shared.large && small == shared.small) {
        return;
    }
    shared.large = large;
    shared.small = small;
    Send(shared);
}

void LightBar(u8 red, u8 green, u8 blue) {
    Shared& shared = GetShared();
    std::lock_guard guard(shared.lock);
    if (shared.coloured && shared.colour[0] == red && shared.colour[1] == green && shared.colour[2] == blue) {
        return;
    }
    shared.coloured = true;
    shared.colour[0] = red;
    shared.colour[1] = green;
    shared.colour[2] = blue;
    Send(shared);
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
