// SPDX-License-Identifier: GPL-3.0-or-later
// libSceMsgDialog: a system-drawn message box (text with OK / Yes-No buttons, a progress bar, or a
// standard system message).
//
// There is no screen to draw on yet, so a dialog is never shown: its text goes to the log. A dialog
// with buttons behaves as if the user had dismissed it right away (running for one status poll,
// then finished). A dialog without buttons stays "running" until the game closes it, as on the PS4.
//
// inFAMOUS Second Son opens exactly one message dialog: a button-less text it shows when a file
// read failed with EIO, after which it polls the status forever. Seeing that open in the log means
// the game has given up, not that this library hangs.
#include <mutex>

#include "base/log.h"
#include "base/types.h"
#include "hle/hle.h"
#include "libs/syslib_util.h"

namespace {

constexpr char kChannel[] = "lib.dialog";
constexpr char kOwnerName[] = "msg";

enum Mode : u32 { kModeUserMsg = 1, kModeProgressBar = 2, kModeSystemMsg = 3 };

// Button sets of a user message.
enum ButtonType : u32 {
    kButtonsOk = 0,
    kButtonsYesNo = 1,
    kButtonsNone = 2,
    kButtonsOkCancel = 3,
    kButtonsWait = 5,       // a "please wait" message, no buttons
    kButtonsWaitCancel = 6,
    kButtonsYesNoFocusNo = 7,
    kButtonsOkCancelFocusCancel = 8,
    kButtonsTwoButtons = 9, // two buttons with texts supplied by the game
};

struct UserMessageParam {
    u32 button_type;
    u32 padding;
    const char* message; // UTF-8
    const void* buttons_param;
    u8 reserved[24];
};
static_assert(sizeof(UserMessageParam) == 0x30);
static_assert(offsetof(UserMessageParam, message) == 0x08);

struct ProgressBarParam {
    u32 bar_type;
    u32 padding;
    const char* message;
    u8 reserved[64];
};
static_assert(sizeof(ProgressBarParam) == 0x50);

struct SystemMessageParam {
    u32 message_type;
    u8 reserved[32];
};
static_assert(sizeof(SystemMessageParam) == 0x24);

// SceMsgDialogParam.
struct Param {
    SysLib::DialogBaseParam base;
    u64 size; // of this structure: 0x88
    u32 mode;
    u32 padding;
    const UserMessageParam* user_msg;
    const ProgressBarParam* progress_bar;
    const SystemMessageParam* system_msg;
    s32 user_id;
    u8 reserved[40];
    u32 padding2;
};
static_assert(sizeof(Param) == 0x88);
static_assert(offsetof(Param, size) == 0x30);
static_assert(offsetof(Param, mode) == 0x38);
static_assert(offsetof(Param, user_msg) == 0x40);
static_assert(offsetof(Param, system_msg) == 0x50);
static_assert(offsetof(Param, user_id) == 0x58);

std::mutex g_mutex;
s32 g_status = SysLib::kDialogNone;
bool g_auto_finish = false; // the open dialog has buttons: nobody is there to press them
bool g_polled = false;      // the running state has been reported once

// sceMsgDialogInitialize: prepares the library; needs the common dialog system and a free screen.
PS4_ABI s32 sceMsgDialogInitialize() {
    std::lock_guard lock(g_mutex);
    if (!SysLib::g_common_dialog_initialized) {
        LOG_WARN(kChannel, "sceMsgDialogInitialize: common dialog system not initialised");
        return SysLib::kDialogErrNotSystemInitialized;
    }
    if (g_status != SysLib::kDialogNone) {
        LOG_WARN(kChannel, "sceMsgDialogInitialize: already initialised");
        return SysLib::kDialogErrAlreadyInitialized;
    }
    const char* expected = nullptr;
    if (!SysLib::g_common_dialog_owner.compare_exchange_strong(expected, kOwnerName)) {
        LOG_WARN(kChannel, "sceMsgDialogInitialize: the \"%s\" dialog is in use", expected);
        return SysLib::kDialogErrBusy;
    }
    g_status = SysLib::kDialogInitialized;
    SYSLIB_CALL(kChannel, "sceMsgDialogInitialize()");
    return 0;
}
HLE_FUNCTION("libSceMsgDialog", "sceMsgDialogInitialize", sceMsgDialogInitialize);

// sceMsgDialogOpen: shows a message. Nothing is drawn; the text is logged (see the file comment
// for how the dialog then ends).
PS4_ABI s32 sceMsgDialogOpen(const Param* param) {
    std::lock_guard lock(g_mutex);
    if (g_status != SysLib::kDialogInitialized && g_status != SysLib::kDialogFinished) {
        LOG_WARN(kChannel, "sceMsgDialogOpen: not initialised or already showing (status %d)",
                 g_status);
        return SysLib::kDialogErrInvalidState;
    }
    if (!param) {
        LOG_WARN(kChannel, "sceMsgDialogOpen: null parameter");
        return SysLib::kDialogErrArgNull;
    }
    if (param->size != sizeof(Param)) {
        LOG_WARN(kChannel, "sceMsgDialogOpen: parameter block of %llu bytes (expected %zu)",
                 static_cast<unsigned long long>(param->size), sizeof(Param));
        return SysLib::kDialogErrParamInvalid;
    }
    if (!SysLib::DialogMagicOk(&param->base)) {
        LOG_WARN(kChannel, "sceMsgDialogOpen: parameter header not initialised by the SDK macro "
                           "(size %llu, magic 0x%x); accepted",
                 static_cast<unsigned long long>(param->base.size), param->base.magic);
    }
    bool has_buttons = false;
    switch (param->mode) {
    case kModeUserMsg: {
        if (!param->user_msg) {
            LOG_WARN(kChannel, "sceMsgDialogOpen: user message without its parameter");
            return SysLib::kDialogErrParamInvalid;
        }
        const u32 type = param->user_msg->button_type;
        has_buttons = type != kButtonsNone && type != kButtonsWait;
        const char* text = param->user_msg->message ? param->user_msg->message : "";
        if (has_buttons) {
            LOG_WARN(kChannel, "sceMsgDialogOpen: the game shows a message (button set %u) that "
                               "nobody can see or answer; treated as dismissed. Text: \"%s\"",
                     type, text);
        } else {
            LOG_ERROR(kChannel, "sceMsgDialogOpen: the game shows a message without buttons and "
                                "waits (in this game: its fatal file-read-error screen; it will "
                                "not continue). Text: \"%s\"",
                      text);
        }
        break;
    }
    case kModeProgressBar:
        LOG_WARN(kChannel, "sceMsgDialogOpen: progress bar \"%s\"; stays running until the game "
                           "closes it",
                 param->progress_bar && param->progress_bar->message ? param->progress_bar->message
                                                                      : "");
        break;
    case kModeSystemMsg:
        has_buttons = true;
        LOG_WARN(kChannel, "sceMsgDialogOpen: system message type %u, not shown; treated as "
                           "dismissed",
                 param->system_msg ? param->system_msg->message_type : 0);
        break;
    default:
        LOG_WARN(kChannel, "sceMsgDialogOpen: unknown mode %u", param->mode);
        return SysLib::kDialogErrParamInvalid;
    }
    g_status = SysLib::kDialogRunning;
    g_auto_finish = has_buttons;
    g_polled = false;
    return 0;
}
HLE_FUNCTION("libSceMsgDialog", "sceMsgDialogOpen", sceMsgDialogOpen);

// sceMsgDialogUpdateStatus: advances the dialog and returns its status (0 none, 1 initialised,
// 2 running, 3 finished). The game polls it while a dialog is open.
PS4_ABI s32 sceMsgDialogUpdateStatus() {
    std::lock_guard lock(g_mutex);
    if (g_status == SysLib::kDialogRunning && g_auto_finish) {
        if (g_polled) {
            g_status = SysLib::kDialogFinished;
        }
        g_polled = true;
    }
    SYSLIB_CALL(kChannel, "sceMsgDialogUpdateStatus -> %d (polled; logged once)", g_status);
    return g_status;
}
HLE_FUNCTION("libSceMsgDialog", "sceMsgDialogUpdateStatus", sceMsgDialogUpdateStatus);

} // namespace
