// SPDX-License-Identifier: GPL-3.0-or-later
// libScePad: the controllers.
//
// This implementation describes one DualShock 4 connected by cable, belonging to the local user.
// Its buttons, sticks, triggers, touch pad finger and motion sensor are what the player does with a
// DualSense or DualShock 4 (its own sensor), an Xbox-style controller or the keyboard and mouse
// (a pose made from keys: host/gamepad.cpp).
// The light bar colour goes to a Sony controller; vibration goes to the controller in use.
#include <algorithm>
#include <cstring>
#include <iterator>

#include "base/log.h"
#include "base/types.h"
#include "hle/hle.h"
#include "host/dualsense.h"
#include "host/gamepad.h"
#include "host/input_tape.h"
#include "libs/syslib_util.h"

namespace {

constexpr char kChannel[] = "lib.pad";

// Error codes of the library (facility 0x8092) and of the device service it reports through.
constexpr s32 kErrInvalidArg = static_cast<s32>(0x80920001);
constexpr s32 kErrInvalidHandle = static_cast<s32>(0x80920003);
constexpr s32 kErrAlreadyOpened = static_cast<s32>(0x80920004);
constexpr s32 kErrNotInitialized = static_cast<s32>(0x80920005);
constexpr s32 kErrInvalidLightBarSetting = static_cast<s32>(0x80920006);
constexpr s32 kErrDeviceInvalidUser = static_cast<s32>(0x809B0001);
constexpr s32 kErrDeviceUserNotLogin = static_cast<s32>(0x809B0081);

constexpr s32 kPortTypeStandard = 0; // the user's ordinary controller
constexpr s32 kPortTypeSpecial = 2;  // wheels, guitars...
constexpr u8 kConnectionTypeLocal = 0;
constexpr s32 kDeviceClassStandard = 0;
constexpr u8 kStickCentre = 0x80;

// ScePadData: one sample of the controller.
struct StickPosition {
    u8 x; // 0 = left, 0x80 = centre, 0xFF = right
    u8 y; // 0 = up, 0x80 = centre, 0xFF = down
};
struct TouchPoint {
    u16 x;
    u16 y;
    u8 id;
    u8 reserved[3];
};
struct TouchData {
    u8 touch_num;
    u8 reserved[3];
    u32 reserved1;
    TouchPoint touch[2];
};
struct ExtensionUnitData {
    u32 extension_unit_id;
    u8 reserved[1];
    u8 data_length;
    u8 data[10];
};
struct PadData {
    u32 buttons; // bit mask: L3 0x2, R3 0x4, Options 0x8, d-pad 0x10..0x80, L2 0x100, R2 0x200,
                 // L1 0x400, R1 0x800, triangle 0x1000, circle 0x2000, cross 0x4000, square 0x8000,
                 // touch pad click 0x100000
    StickPosition left_stick;
    StickPosition right_stick;
    u8 l2; // 0 = released .. 0xFF = fully pressed
    u8 r2;
    u8 padding[2];
    float orientation[4];      // quaternion x, y, z, w
    float acceleration[3];
    float angular_velocity[3];
    TouchData touch_data;
    bool connected;
    u64 timestamp; // microseconds, monotonic
    ExtensionUnitData extension_unit_data;
    u8 connected_count; // how many times the controller has been connected since the port opened
    u8 reserved[2];
    u8 device_unique_data_len;
    u8 device_unique_data[12];
};
static_assert(sizeof(PadData) == 0x78);
static_assert(offsetof(PadData, left_stick) == 0x04);
static_assert(offsetof(PadData, l2) == 0x08);
static_assert(offsetof(PadData, orientation) == 0x0C);
static_assert(offsetof(PadData, acceleration) == 0x1C);
static_assert(offsetof(PadData, angular_velocity) == 0x28);
static_assert(offsetof(PadData, touch_data) == 0x34);
static_assert(offsetof(PadData, connected) == 0x4C);
static_assert(offsetof(PadData, timestamp) == 0x50);
static_assert(offsetof(PadData, extension_unit_data) == 0x58);
static_assert(offsetof(PadData, connected_count) == 0x68);
static_assert(offsetof(PadData, device_unique_data) == 0x6C);

// ScePadControllerInformation.
struct ControllerInformation {
    float touch_pad_pixel_density; // dots per millimetre
    u16 touch_pad_resolution_x;
    u16 touch_pad_resolution_y;
    u8 dead_zone_left;  // stick dead zone, in the 0..255 units of StickPosition
    u8 dead_zone_right;
    u8 connection_type;
    u8 connected_count;
    bool connected;
    s32 device_class;
    u8 reserved[8];
};
static_assert(sizeof(ControllerInformation) == 0x1C);
static_assert(offsetof(ControllerInformation, dead_zone_left) == 0x08);
static_assert(offsetof(ControllerInformation, connection_type) == 0x0A);
static_assert(offsetof(ControllerInformation, connected) == 0x0C);
static_assert(offsetof(ControllerInformation, device_class) == 0x10);

struct LightBarParam {
    u8 r, g, b;
    u8 reserved[1];
};
static_assert(sizeof(LightBarParam) == 4);

struct VibrationParam {
    u8 large_motor; // 0 = off .. 0xFF
    u8 small_motor;
};
static_assert(sizeof(VibrationParam) == 2);

// What the DualShock 4 reports about itself.
constexpr float kTouchPadPixelDensity = 44.86f;
constexpr u16 kTouchPadWidth = 1920;
constexpr u16 kTouchPadHeight = 943;
constexpr u8 kStickDeadZone = 13;

struct Port {
    s32 user_id = 0;
    s32 type = 0;
    s32 index = 0;
    bool has_controller = false; // only the local user's standard port has one
};

bool g_initialized = false;
SysLib::IdTable<Port, 8> g_ports(1);

// scePadInit: starts the library.
PS4_ABI s32 scePadInit() {
    SYSLIB_CALL(kChannel, "scePadInit()");
    g_initialized = true;
    return 0;
}
HLE_FUNCTION("libScePad", "scePadInit", scePadInit);

// scePadOpen: opens the controller port of a user and returns a handle (>= 0) for the calls below.
// `param` is reserved and must be null on the PS4; a non-null value is only logged.
PS4_ABI s32 scePadOpen(s32 user_id, s32 type, s32 index, const void* param) {
    if (!g_initialized) {
        LOG_WARN(kChannel, "scePadOpen: library not initialised");
        return kErrNotInitialized;
    }
    if (user_id < 0) {
        LOG_WARN(kChannel, "scePadOpen: invalid user id %d", user_id);
        return kErrDeviceInvalidUser;
    }
    if (user_id != SysLib::kLocalUserId) {
        LOG_WARN(kChannel, "scePadOpen: user 0x%x is not logged in", user_id);
        return kErrDeviceUserNotLogin;
    }
    if ((type != kPortTypeStandard && type != kPortTypeSpecial) || index != 0) {
        LOG_WARN(kChannel, "scePadOpen: unsupported port type %d / index %d", type, index);
        return kErrInvalidArg;
    }
    if (param) {
        LOG_WARN(kChannel, "scePadOpen: non-null open parameter ignored");
    }
    bool already = false;
    g_ports.ForEach([&](s32, Port& p) {
        already |= p.user_id == user_id && p.type == type && p.index == index;
    });
    if (already) {
        LOG_WARN(kChannel, "scePadOpen: port (user 0x%x, type %d, index %d) is already open",
                 user_id, type, index);
        return kErrAlreadyOpened;
    }
    Port port;
    port.user_id = user_id;
    port.type = type;
    port.index = index;
    port.has_controller = type == kPortTypeStandard;
    const s32 handle = g_ports.Add(port);
    if (handle < 0) {
        LOG_WARN(kChannel, "scePadOpen: no free handle");
        return kErrInvalidArg;
    }
    LOG_INFO(kChannel, "scePadOpen(user=0x%x, type=%d, index=%d) -> handle %d (%s)", user_id, type,
             index, handle, port.has_controller ? "controller connected" : "nothing connected");
    return handle;
}
HLE_FUNCTION("libScePad", "scePadOpen", scePadOpen);

// scePadClose: closes a port handle.
PS4_ABI s32 scePadClose(s32 handle) {
    if (!g_ports.Remove(handle)) {
        LOG_WARN(kChannel, "scePadClose: invalid handle %d", handle);
        return kErrInvalidHandle;
    }
    LOG_INFO(kChannel, "scePadClose(handle=%d)", handle);
    return 0;
}
HLE_FUNCTION("libScePad", "scePadClose", scePadClose);

// scePadReadState: the controller's current state.
PS4_ABI s32 scePadReadState(s32 handle, PadData* data) {
    Port port;
    if (!g_ports.Get(handle, &port)) {
        SYSLIB_WARN_ONCE(kChannel, "scePadReadState: invalid handle %d", handle);
        return kErrInvalidHandle;
    }
    if (!data) {
        SYSLIB_WARN_ONCE(kChannel, "scePadReadState: null output pointer");
        return kErrInvalidArg;
    }
    std::memset(data, 0, sizeof(*data));
    data->left_stick = {kStickCentre, kStickCentre};
    data->right_stick = {kStickCentre, kStickCentre};
    data->orientation[3] = 1.0f; // identity quaternion
    data->connected = port.has_controller;
    data->connected_count = port.has_controller ? 1 : 0;
    data->timestamp = SysLib::NowMicros();
    if (port.has_controller) {
        Host::Gamepad::State hands;
        Host::Gamepad::Read(&hands);
        if (Host::Gamepad::AtRestForGame(hands)) {
            hands = Host::Gamepad::State{}; // a question of the port's has the controller
        }
        Host::InputTape::Pass(&hands); // input_record keeps it; input_replay hands the game a recording instead
        data->buttons = hands.buttons;
        data->left_stick = {hands.left_x, hands.left_y};
        data->right_stick = {hands.right_x, hands.right_y};
        data->l2 = hands.l2;
        data->r2 = hands.r2;
        // The motion sensor: a Sony controller's own, or the pose made from keys (host/gamepad.h);
        // at rest, lying flat and still.
        std::memcpy(data->orientation, hands.orientation, sizeof(data->orientation));
        for (u32 i = 0; i < 3; ++i) { // the PS4 hands the game g (shadPS4 does the same; the legacy
            data->acceleration[i] = hands.acceleration[i] / 9.80665f; // build's study of the shake: 2.5 g)
        }
        std::memcpy(data->angular_velocity, hands.angular_velocity, sizeof(data->angular_velocity));
        // A finger on the touch pad (a key or the Xbox controller's Back): one point, the same id
        // while it stays, a new one for the next press (as the pad numbers its touches).
        static u8 touch_id = 0;
        static bool touching = false;
        if (hands.fingers > 0) { // a Sony controller's own fingers, where they are (swipes, two fingers)
            // At most the two points PadData has room for, whatever the source says.
            const u32 fingers = std::min<u32>(hands.fingers, std::size(data->touch_data.touch));
            data->touch_data.touch_num = static_cast<u8>(fingers);
            for (u32 i = 0; i < fingers; ++i) {
                data->touch_data.touch[i] = TouchPoint{hands.finger[i].x, hands.finger[i].y, hands.finger[i].id, {}};
            }
            touching = false;
        } else if (hands.touch != Host::Gamepad::kNoTouch) {
            if (!touching) {
                touch_id = static_cast<u8>((touch_id + 1) & 0x7F);
                touching = true;
            }
            const u16 x = hands.touch == Host::Gamepad::kTouchLeft    ? kTouchPadWidth / 4
                          : hands.touch == Host::Gamepad::kTouchRight ? kTouchPadWidth * 3 / 4
                                                                      : kTouchPadWidth / 2;
            data->touch_data.touch_num = 1;
            data->touch_data.touch[0] = TouchPoint{x, static_cast<u16>(kTouchPadHeight / 2), touch_id, {}};
        } else {
            touching = false;
        }
    }
    SYSLIB_CALL(kChannel, "scePadReadState(handle=%d) -> connected=%d (polled; logged once)", handle,
                port.has_controller ? 1 : 0);
    return 0;
}
HLE_FUNCTION("libScePad", "scePadReadState", scePadReadState);

// scePadGetControllerInformation: fixed properties of the controller on a port.
PS4_ABI s32 scePadGetControllerInformation(s32 handle, ControllerInformation* info) {
    Port port;
    if (!g_ports.Get(handle, &port)) {
        LOG_WARN(kChannel, "scePadGetControllerInformation: invalid handle %d", handle);
        return kErrInvalidHandle;
    }
    if (!info) {
        LOG_WARN(kChannel, "scePadGetControllerInformation: null output pointer");
        return kErrInvalidArg;
    }
    std::memset(info, 0, sizeof(*info));
    info->touch_pad_pixel_density = kTouchPadPixelDensity;
    info->touch_pad_resolution_x = kTouchPadWidth;
    info->touch_pad_resolution_y = kTouchPadHeight;
    info->dead_zone_left = kStickDeadZone;
    info->dead_zone_right = kStickDeadZone;
    info->connection_type = kConnectionTypeLocal;
    info->connected_count = port.has_controller ? 1 : 0;
    info->connected = port.has_controller;
    info->device_class = kDeviceClassStandard;
    SYSLIB_CALL(kChannel, "scePadGetControllerInformation(handle=%d) -> DualShock 4, connected=%d",
                handle, port.has_controller ? 1 : 0);
    return 0;
}
HLE_FUNCTION("libScePad", "scePadGetControllerInformation", scePadGetControllerInformation);

// scePadSetLightBar: colour of the controller's light bar. The PS4 refuses colours too dark to
// see (all three components below 13). Accepted and logged; no real controller is driven.
PS4_ABI s32 scePadSetLightBar(s32 handle, const LightBarParam* param) {
    if (!g_ports.Contains(handle)) {
        SYSLIB_WARN_ONCE(kChannel, "scePadSetLightBar: invalid handle %d", handle);
        return kErrInvalidHandle;
    }
    if (!param) {
        SYSLIB_WARN_ONCE(kChannel, "scePadSetLightBar: null parameter");
        return kErrInvalidArg;
    }
    if (param->r < 13 && param->g < 13 && param->b < 13) {
        SYSLIB_WARN_ONCE(kChannel, "scePadSetLightBar: colour %u,%u,%u is too dark, refused",
                         param->r, param->g, param->b);
        return kErrInvalidLightBarSetting;
    }
    Host::DualSense::LightBar(param->r, param->g, param->b);
    SYSLIB_CALL(kChannel, "scePadSetLightBar(handle=%d, rgb=%u,%u,%u): to a Sony controller's light bar",
                handle, param->r, param->g, param->b);
    return 0;
}
HLE_FUNCTION("libScePad", "scePadSetLightBar", scePadSetLightBar);

// scePadSetVibration: strength of the two rumble motors, sent to the controller in use (a Sony
// controller, an Xbox-style one).
PS4_ABI s32 scePadSetVibration(s32 handle, const VibrationParam* param) {
    if (!g_ports.Contains(handle)) {
        SYSLIB_WARN_ONCE(kChannel, "scePadSetVibration: invalid handle %d", handle);
        return kErrInvalidHandle;
    }
    if (!param) {
        SYSLIB_WARN_ONCE(kChannel, "scePadSetVibration: null parameter");
        return kErrInvalidArg;
    }
    Host::Gamepad::Rumble(param->large_motor, param->small_motor);
    SYSLIB_CALL(kChannel, "scePadSetVibration(handle=%d, large=%u, small=%u) (logged once)",
                handle, param->large_motor, param->small_motor);
    return 0;
}
HLE_FUNCTION("libScePad", "scePadSetVibration", scePadSetVibration);

} // namespace
