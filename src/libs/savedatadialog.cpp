// SPDX-License-Identifier: GPL-3.0-or-later
// libSceSaveDataDialog: the system's save dialogs (a list of saves, a message with buttons, an
// error code, a progress bar), drawn by the PS4 over the game. Facts (layouts, values) from the
// PS4's interface as other projects document it; written here.
//
// There is no dialog on the screen yet: Open finishes at once with the answer a player most
// often gives (OK, or YES to a question), and the log says what the game asked. The game then
// goes on as after a real dialog.
#include <cstring>
#include <mutex>

#include "base/log.h"
#include "base/types.h"
#include "hle/hle.h"
#include "libs/syslib_util.h"

namespace {

constexpr const char* kChannel = "lib.savedialog";

// CommonDialog: status and errors shared by the system's dialogs.
enum Status : u32 { kNone = 0, kInitialized = 1, kRunning = 2, kFinished = 3 };
constexpr s32 kErrNotInitialized = static_cast<s32>(0x80B80003);
constexpr s32 kErrAlreadyInitialized = static_cast<s32>(0x80B80004);
constexpr s32 kErrNotFinished = static_cast<s32>(0x80B80005);
constexpr s32 kErrInvalidState = static_cast<s32>(0x80B80006);

// SceSaveDataDialogParam: a 48-byte common header, then the size, the mode (1 list, 2 a
// message of the game, 3 a system message, 4 an error code, 5 a progress bar), the kind
// (1 save, 2 load, 3 delete), and pointers to what each mode shows, then the game's own value.
constexpr size_t kParamMode = 0x34, kParamDispType = 0x38, kParamUserMessage = 0x50, kParamUserData = 0x70;
// SceSaveDataDialogUserMessageParam: the buttons (0 OK, 1 YES/NO, 2 none, 3 OK/CANCEL), the kind
// of message, the text.
constexpr size_t kMessageButtons = 0x00, kMessageText = 0x08;

// SceSaveDataDialogResult.
struct Result {
    u32 mode;
    u32 result;    // 0 OK, 1 canceled by the user
    u32 button_id; // 1 OK or YES, 2 NO
    u32 padding;
    void* dir_name;
    void* param;
    void* user_data;
    u8 reserved[32];
};
static_assert(sizeof(Result) == 72);

std::mutex g_mutex;
bool g_initialized = false;
Status g_status = kNone;
u32 g_mode = 0;
void* g_user_data = nullptr;

template <typename T>
T Read(const void* base, size_t offset) {
    T value{};
    std::memcpy(&value, static_cast<const u8*>(base) + offset, sizeof(T));
    return value;
}

} // namespace

PS4_ABI s32 sceSaveDataDialogInitialize() {
    std::lock_guard lock(g_mutex);
    if (g_initialized) {
        return kErrAlreadyInitialized;
    }
    g_initialized = true;
    g_status = kInitialized;
    SYSLIB_CALL(kChannel, "sceSaveDataDialogInitialize()");
    return 0;
}
HLE_FUNCTION("libSceSaveDataDialog", "sceSaveDataDialogInitialize", sceSaveDataDialogInitialize);

// Opens a dialog: here it is answered at once (see the top of the file).
PS4_ABI s32 sceSaveDataDialogOpen(const void* param) {
    std::lock_guard lock(g_mutex);
    if (!g_initialized) {
        return kErrNotInitialized;
    }
    if (param == nullptr || g_status == kRunning) {
        return kErrInvalidState;
    }
    g_mode = Read<u32>(param, kParamMode);
    const u32 kind = Read<u32>(param, kParamDispType);
    g_user_data = Read<void*>(param, kParamUserData);
    const void* message = Read<const void*>(param, kParamUserMessage);
    if (g_mode == 2 && message != nullptr) {
        const char* text = Read<const char*>(message, kMessageText);
        LOG_INFO(kChannel, "sceSaveDataDialogOpen: the game asks (kind %u, buttons %u): \"%.200s\"; answered OK/YES",
                 kind, Read<u32>(message, kMessageButtons), text != nullptr ? text : "");
    } else {
        LOG_INFO(kChannel, "sceSaveDataDialogOpen: mode %u, kind %u; answered OK at once", g_mode, kind);
    }
    g_status = kFinished;
    return 0;
}
HLE_FUNCTION("libSceSaveDataDialog", "sceSaveDataDialogOpen", sceSaveDataDialogOpen);

PS4_ABI u32 sceSaveDataDialogUpdateStatus() {
    std::lock_guard lock(g_mutex);
    return g_status;
}
HLE_FUNCTION("libSceSaveDataDialog", "sceSaveDataDialogUpdateStatus", sceSaveDataDialogUpdateStatus);

PS4_ABI s32 sceSaveDataDialogGetResult(Result* result) {
    std::lock_guard lock(g_mutex);
    if (!g_initialized) {
        return kErrNotInitialized;
    }
    if (result == nullptr) {
        return kErrInvalidState;
    }
    if (g_status != kFinished) {
        return kErrNotFinished;
    }
    result->mode = g_mode;
    result->result = 0;    // OK
    result->button_id = 1; // OK / YES
    result->user_data = g_user_data;
    return 0;
}
HLE_FUNCTION("libSceSaveDataDialog", "sceSaveDataDialogGetResult", sceSaveDataDialogGetResult);

PS4_ABI s32 sceSaveDataDialogTerminate() {
    std::lock_guard lock(g_mutex);
    if (!g_initialized) {
        return kErrNotInitialized;
    }
    g_initialized = false;
    g_status = kNone;
    SYSLIB_CALL(kChannel, "sceSaveDataDialogTerminate()");
    return 0;
}
HLE_FUNCTION("libSceSaveDataDialog", "sceSaveDataDialogTerminate", sceSaveDataDialogTerminate);
