// SPDX-License-Identifier: GPL-3.0-or-later
// libSceErrorDialog: the system's "An error has occurred (code)" box. The game uses it to tell
// the user about network and account errors.
//
// There is no screen to draw on yet: the error code goes to the log and the dialog behaves as if
// the user had pressed OK right away (running for one status poll, then finished).
#include <mutex>

#include "base/log.h"
#include "base/types.h"
#include "hle/hle.h"
#include "libs/syslib_util.h"

namespace {

constexpr char kChannel[] = "lib.dialog";

// Error codes of this library (facility 0x80ED; it does not use the common dialog codes).
constexpr s32 kErrNotInitialized = static_cast<s32>(0x80ED0001);
constexpr s32 kErrAlreadyInitialized = static_cast<s32>(0x80ED0002);
constexpr s32 kErrParamInvalid = static_cast<s32>(0x80ED0003);
constexpr s32 kErrInvalidState = static_cast<s32>(0x80ED0005);

// SceErrorDialogParam.
struct Param {
    s32 size; // of this structure: 16
    s32 error_code;
    s32 user_id;
    s32 reserved;
};
static_assert(sizeof(Param) == 16);

std::mutex g_mutex;
s32 g_status = SysLib::kDialogNone;
bool g_polled = false; // the running state has been reported once

// sceErrorDialogInitialize: prepares the library.
PS4_ABI s32 sceErrorDialogInitialize() {
    std::lock_guard lock(g_mutex);
    if (g_status != SysLib::kDialogNone) {
        LOG_WARN(kChannel, "sceErrorDialogInitialize: already initialised");
        return kErrAlreadyInitialized;
    }
    g_status = SysLib::kDialogInitialized;
    SYSLIB_CALL(kChannel, "sceErrorDialogInitialize()");
    return 0;
}
HLE_FUNCTION("libSceErrorDialog", "sceErrorDialogInitialize", sceErrorDialogInitialize);

// sceErrorDialogTerminate: closes a dialog that is still open and shuts the library down.
PS4_ABI s32 sceErrorDialogTerminate() {
    std::lock_guard lock(g_mutex);
    if (g_status == SysLib::kDialogNone) {
        LOG_WARN(kChannel, "sceErrorDialogTerminate: not initialised");
        return kErrNotInitialized;
    }
    g_status = SysLib::kDialogNone;
    SYSLIB_CALL(kChannel, "sceErrorDialogTerminate()");
    return 0;
}
HLE_FUNCTION("libSceErrorDialog", "sceErrorDialogTerminate", sceErrorDialogTerminate);

// sceErrorDialogOpen: shows the system's error box for an error code. Nothing is drawn; the code
// is logged and the dialog finishes by itself.
PS4_ABI s32 sceErrorDialogOpen(const Param* param) {
    std::lock_guard lock(g_mutex);
    if (g_status != SysLib::kDialogInitialized && g_status != SysLib::kDialogFinished) {
        LOG_WARN(kChannel, "sceErrorDialogOpen: not initialised or already showing (status %d)",
                 g_status);
        return kErrInvalidState;
    }
    if (!param || param->size != static_cast<s32>(sizeof(Param))) {
        LOG_WARN(kChannel, "sceErrorDialogOpen: missing or wrongly sized parameter");
        return kErrParamInvalid;
    }
    LOG_WARN(kChannel, "sceErrorDialogOpen: the game reports system error 0x%08X to user 0x%x; "
                       "not shown, treated as dismissed",
             static_cast<u32>(param->error_code), param->user_id);
    g_status = SysLib::kDialogRunning;
    g_polled = false;
    return 0;
}
HLE_FUNCTION("libSceErrorDialog", "sceErrorDialogOpen", sceErrorDialogOpen);

// sceErrorDialogUpdateStatus: advances the dialog and returns its status (0 none, 1 initialised,
// 2 running, 3 finished).
PS4_ABI s32 sceErrorDialogUpdateStatus() {
    std::lock_guard lock(g_mutex);
    if (g_status == SysLib::kDialogRunning) {
        if (g_polled) {
            g_status = SysLib::kDialogFinished;
        }
        g_polled = true;
    }
    SYSLIB_CALL(kChannel, "sceErrorDialogUpdateStatus -> %d (polled; logged once)", g_status);
    return g_status;
}
HLE_FUNCTION("libSceErrorDialog", "sceErrorDialogUpdateStatus", sceErrorDialogUpdateStatus);

} // namespace
