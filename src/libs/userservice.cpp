// SPDX-License-Identifier: GPL-3.0-or-later
// libSceUserService: who is logged in on the console.
//
// This implementation describes a console with exactly one local user (SysLib::kLocalUserId) who
// was logged in before the game started and never logs out. No second user ever appears.
#include <mutex>

#include "base/log.h"
#include "base/types.h"
#include "hle/hle.h"
#include "libs/syslib_util.h"

namespace {

constexpr char kChannel[] = "lib.user";

// Error codes of the library (facility 0x8096).
constexpr s32 kErrNotInitialized = static_cast<s32>(0x80960002);
constexpr s32 kErrAlreadyInitialized = static_cast<s32>(0x80960003);
constexpr s32 kErrInvalidArgument = static_cast<s32>(0x80960005);
constexpr s32 kErrNoEvent = static_cast<s32>(0x80960007);

constexpr int kMaxLoginUsers = 4;

struct InitializeParams {
    s32 priority; // priority of the library's internal thread
};
static_assert(sizeof(InitializeParams) == 4);

struct LoginUserIdList {
    s32 user_id[kMaxLoginUsers]; // unused slots hold kInvalidUserId
};
static_assert(sizeof(LoginUserIdList) == 16);

enum EventType : s32 { kEventLogin = 0, kEventLogout = 1 };

struct Event {
    s32 type;
    s32 user_id;
};
static_assert(sizeof(Event) == 8);

std::mutex g_mutex;
bool g_initialized = false;
// The PS4 reports the users that were already logged in when the library was initialised as login
// events on the first polls. One user here, so one pending event after each initialisation.
bool g_login_event_pending = false;

// sceUserServiceInitialize: starts the service. `params` may be null (default thread priority).
PS4_ABI s32 sceUserServiceInitialize(const InitializeParams* params) {
    std::lock_guard lock(g_mutex);
    SYSLIB_CALL(kChannel, "sceUserServiceInitialize(priority=%d)", params ? params->priority : -1);
    if (g_initialized) {
        LOG_WARN(kChannel, "sceUserServiceInitialize: already initialised");
        return kErrAlreadyInitialized;
    }
    g_initialized = true;
    g_login_event_pending = true;
    return 0;
}
HLE_FUNCTION("libSceUserService", "sceUserServiceInitialize", sceUserServiceInitialize);

// sceUserServiceTerminate: stops the service.
PS4_ABI s32 sceUserServiceTerminate() {
    std::lock_guard lock(g_mutex);
    SYSLIB_CALL(kChannel, "sceUserServiceTerminate()");
    if (!g_initialized) {
        LOG_WARN(kChannel, "sceUserServiceTerminate: not initialised");
        return kErrNotInitialized;
    }
    g_initialized = false;
    g_login_event_pending = false;
    return 0;
}
HLE_FUNCTION("libSceUserService", "sceUserServiceTerminate", sceUserServiceTerminate);

// sceUserServiceGetInitialUser: the user who started the game.
PS4_ABI s32 sceUserServiceGetInitialUser(s32* user_id) {
    std::lock_guard lock(g_mutex);
    SYSLIB_CALL(kChannel, "sceUserServiceGetInitialUser() -> 0x%x", SysLib::kLocalUserId);
    if (!g_initialized) {
        LOG_WARN(kChannel, "sceUserServiceGetInitialUser: not initialised");
        return kErrNotInitialized;
    }
    if (!user_id) {
        LOG_WARN(kChannel, "sceUserServiceGetInitialUser: null output pointer");
        return kErrInvalidArgument;
    }
    *user_id = SysLib::kLocalUserId;
    return 0;
}
HLE_FUNCTION("libSceUserService", "sceUserServiceGetInitialUser", sceUserServiceGetInitialUser);

// sceUserServiceGetLoginUserIdList: the (up to four) users logged in right now.
PS4_ABI s32 sceUserServiceGetLoginUserIdList(LoginUserIdList* list) {
    std::lock_guard lock(g_mutex);
    SYSLIB_CALL(kChannel, "sceUserServiceGetLoginUserIdList() -> one user, 0x%x",
                SysLib::kLocalUserId);
    if (!g_initialized) {
        LOG_WARN(kChannel, "sceUserServiceGetLoginUserIdList: not initialised");
        return kErrNotInitialized;
    }
    if (!list) {
        LOG_WARN(kChannel, "sceUserServiceGetLoginUserIdList: null output pointer");
        return kErrInvalidArgument;
    }
    list->user_id[0] = SysLib::kLocalUserId;
    for (int i = 1; i < kMaxLoginUsers; ++i) {
        list->user_id[i] = SysLib::kInvalidUserId;
    }
    return 0;
}
HLE_FUNCTION("libSceUserService", "sceUserServiceGetLoginUserIdList",
             sceUserServiceGetLoginUserIdList);

// sceUserServiceGetEvent: next login / logout event, or "no event". The game polls it every frame.
// Delivers the login of the local user once after initialisation; nobody logs in or out later.
PS4_ABI s32 sceUserServiceGetEvent(Event* event) {
    std::lock_guard lock(g_mutex);
    if (!g_initialized) {
        SYSLIB_WARN_ONCE(kChannel, "sceUserServiceGetEvent: not initialised");
        return kErrNotInitialized;
    }
    if (!event) {
        SYSLIB_WARN_ONCE(kChannel, "sceUserServiceGetEvent: null output pointer");
        return kErrInvalidArgument;
    }
    if (g_login_event_pending) {
        g_login_event_pending = false;
        event->type = kEventLogin;
        event->user_id = SysLib::kLocalUserId;
        LOG_INFO(kChannel, "sceUserServiceGetEvent -> login of user 0x%x", SysLib::kLocalUserId);
        return 0;
    }
    SYSLIB_CALL(kChannel, "sceUserServiceGetEvent -> no event (polled; logged once)");
    return kErrNoEvent;
}
HLE_FUNCTION("libSceUserService", "sceUserServiceGetEvent", sceUserServiceGetEvent);

} // namespace
