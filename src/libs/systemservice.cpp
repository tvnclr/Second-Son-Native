// SPDX-License-Identifier: GPL-3.0-or-later
// libSceSystemService: console settings the game asks about (language, date and time format, which
// button confirms), the state of the system UI, and the queue of system events (resume, safe-area
// change, invitations...).
//
// This implementation answers as a console set to English with European formats, on which nothing
// ever happens: the game is always in the foreground, the system UI never covers it and no system
// event is ever queued.
#include <cstring>

#include <windows.h>

#include "base/log.h"
#include "base/types.h"
#include "core/runtime.h"
#include "hle/hle.h"
#include "libs/syslib_util.h"

namespace {

constexpr char kChannel[] = "lib.system";

// Error codes of the library (facility 0x80A1).
constexpr s32 kErrParameter = static_cast<s32>(0x80A10003);
constexpr s32 kErrNoEvent = static_cast<s32>(0x80A10004);

// Parameter ids of sceSystemServiceParamGetInt / GetString.
enum ParamId : s32 {
    kParamLang = 1,
    kParamDateFormat = 2,
    kParamTimeFormat = 3,
    kParamTimeZone = 4,      // minutes east of UTC
    kParamSummertime = 5,    // 1 while daylight saving time is in effect
    kParamSystemName = 6,    // string: the console's name
    kParamGameParentalLevel = 7,
    kParamEnterButtonAssign = 1000,
};

// Values the console is configured with here.
constexpr s32 kDateFormatDdMmYyyy = 1; // 0 YYYYMMDD, 1 DDMMYYYY, 2 MMDDYYYY
constexpr s32 kTimeFormat24Hour = 1;   // 0 12-hour, 1 24-hour
constexpr s32 kParentalLevelOff = 0;
constexpr s32 kEnterButtonCross = 1;   // 0 circle (Japanese consoles), 1 cross
constexpr char kSystemName[] = "PS4-SSN";
constexpr u64 kSystemNameMax = 65; // the PS4's limit, terminator included

// SceSystemServiceStatus.
struct Status {
    s32 event_num; // system events waiting for sceSystemServiceReceiveEvent
    bool is_system_ui_overlaid;
    bool is_in_background_execution;
    bool is_cpu_mode7_cpu_normal;
    bool is_game_live_streaming_on_air;
    bool is_out_of_vr_play_area;
    u8 reserved[125];
};
static_assert(sizeof(Status) == 0x88);
static_assert(offsetof(Status, is_system_ui_overlaid) == 4);

// SceSystemServiceDisplaySafeAreaInfo.
struct DisplaySafeAreaInfo {
    float ratio; // share of the screen the user chose as visible, 0.9 .. 1.0
    u8 reserved[128];
};
static_assert(sizeof(DisplaySafeAreaInfo) == 0x84);

// SceSystemServiceEvent: a type followed by 8192 bytes whose meaning depends on the type.
struct Event {
    s32 type;
    u8 param[8192];
};
static_assert(sizeof(Event) == 0x2004);

// Time zone of the host, in the PS4's terms.
void HostTimeZone(s32* minutes_east, s32* summertime) {
    TIME_ZONE_INFORMATION tz{};
    const DWORD mode = GetTimeZoneInformation(&tz);
    s32 bias = tz.Bias; // minutes west of UTC, without the seasonal part
    const bool daylight = mode == TIME_ZONE_ID_DAYLIGHT;
    bias += daylight ? tz.DaylightBias : (mode == TIME_ZONE_ID_STANDARD ? tz.StandardBias : 0);
    *minutes_east = -bias;
    *summertime = daylight ? 1 : 0;
}

// sceSystemServiceParamGetInt: one integer setting of the console.
PS4_ABI s32 sceSystemServiceParamGetInt(s32 param_id, s32* value) {
    if (!value) {
        LOG_WARN(kChannel, "sceSystemServiceParamGetInt(%d): null output pointer", param_id);
        return kErrParameter;
    }
    s32 tz_minutes = 0, summertime = 0;
    switch (param_id) {
    case kParamLang: // the setting game_language (English US by default): the game's language
        *value = static_cast<s32>(Config::Get().game_language);
        break;
    case kParamDateFormat:
        *value = kDateFormatDdMmYyyy;
        break;
    case kParamTimeFormat:
        *value = kTimeFormat24Hour;
        break;
    case kParamTimeZone:
        HostTimeZone(&tz_minutes, &summertime);
        *value = tz_minutes;
        break;
    case kParamSummertime:
        HostTimeZone(&tz_minutes, &summertime);
        *value = summertime;
        break;
    case kParamGameParentalLevel:
        *value = kParentalLevelOff;
        break;
    case kParamEnterButtonAssign:
        *value = kEnterButtonCross;
        break;
    default:
        LOG_WARN(kChannel, "sceSystemServiceParamGetInt: unknown parameter id %d", param_id);
        return kErrParameter;
    }
    SYSLIB_CALL(kChannel, "sceSystemServiceParamGetInt(id=%d) -> %d", param_id, *value);
    return 0;
}
HLE_FUNCTION("libSceSystemService", "sceSystemServiceParamGetInt", sceSystemServiceParamGetInt);

// sceSystemServiceParamGetString: one string setting of the console. The only string parameter is
// the console's name.
PS4_ABI s32 sceSystemServiceParamGetString(s32 param_id, char* buffer, u64 buffer_size) {
    if (!buffer || buffer_size == 0) {
        LOG_WARN(kChannel, "sceSystemServiceParamGetString(%d): no buffer", param_id);
        return kErrParameter;
    }
    if (param_id != kParamSystemName) {
        LOG_WARN(kChannel, "sceSystemServiceParamGetString: unknown parameter id %d", param_id);
        return kErrParameter;
    }
    const u64 limit = buffer_size < kSystemNameMax ? buffer_size : kSystemNameMax;
    const u64 length = sizeof(kSystemName) - 1 < limit - 1 ? sizeof(kSystemName) - 1 : limit - 1;
    std::memcpy(buffer, kSystemName, length);
    buffer[length] = '\0';
    SYSLIB_CALL(kChannel, "sceSystemServiceParamGetString(id=%d, size=%llu) -> \"%s\"", param_id,
                static_cast<unsigned long long>(buffer_size), buffer);
    return 0;
}
HLE_FUNCTION("libSceSystemService", "sceSystemServiceParamGetString",
             sceSystemServiceParamGetString);

// sceSystemServiceGetStatus: number of queued system events and what the system is doing to the
// game. The game polls it every frame. Only the documented fields are written.
PS4_ABI s32 sceSystemServiceGetStatus(Status* status) {
    if (!status) {
        SYSLIB_WARN_ONCE(kChannel, "sceSystemServiceGetStatus: null output pointer");
        return kErrParameter;
    }
    status->event_num = 0;
    status->is_system_ui_overlaid = false;
    status->is_in_background_execution = false;
    status->is_cpu_mode7_cpu_normal = true;
    status->is_game_live_streaming_on_air = false;
    status->is_out_of_vr_play_area = false;
    SYSLIB_CALL(kChannel, "sceSystemServiceGetStatus -> no events, foreground (polled; logged once)");
    return 0;
}
HLE_FUNCTION("libSceSystemService", "sceSystemServiceGetStatus", sceSystemServiceGetStatus);

// sceSystemServiceReceiveEvent: takes the next system event. None is ever queued here.
PS4_ABI s32 sceSystemServiceReceiveEvent(Event* event) {
    if (!event) {
        SYSLIB_WARN_ONCE(kChannel, "sceSystemServiceReceiveEvent: null output pointer");
        return kErrParameter;
    }
    SYSLIB_CALL(kChannel, "sceSystemServiceReceiveEvent -> no event");
    return kErrNoEvent;
}
HLE_FUNCTION("libSceSystemService", "sceSystemServiceReceiveEvent", sceSystemServiceReceiveEvent);

// sceSystemServiceHideSplashScreen: removes the system's splash picture shown while the game
// loads. There is no splash screen here; the call is recorded because it marks the moment the game
// considers itself ready to show its own picture.
PS4_ABI s32 sceSystemServiceHideSplashScreen() {
    SYSLIB_CALL(kChannel, "sceSystemServiceHideSplashScreen()");
    return 0;
}
HLE_FUNCTION("libSceSystemService", "sceSystemServiceHideSplashScreen",
             sceSystemServiceHideSplashScreen);

// sceSystemServiceGetDisplaySafeAreaInfo: how much of the screen the user's television shows
// ("display area" setting). A monitor shows everything: ratio 1.0.
PS4_ABI s32 sceSystemServiceGetDisplaySafeAreaInfo(DisplaySafeAreaInfo* info) {
    if (!info) {
        LOG_WARN(kChannel, "sceSystemServiceGetDisplaySafeAreaInfo: null output pointer");
        return kErrParameter;
    }
    info->ratio = 1.0f;
    SYSLIB_CALL(kChannel, "sceSystemServiceGetDisplaySafeAreaInfo -> ratio 1.0");
    return 0;
}
HLE_FUNCTION("libSceSystemService", "sceSystemServiceGetDisplaySafeAreaInfo",
             sceSystemServiceGetDisplaySafeAreaInfo);

} // namespace
