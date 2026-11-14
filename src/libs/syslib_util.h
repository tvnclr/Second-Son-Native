// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <atomic>
#include <chrono>
#include <mutex>

#include "base/log.h"
#include "base/types.h"

// Helpers shared by the system-library files of this folder (user service, pad, audio, network...).
// Header only: each library keeps its own state in its own .cpp file.
namespace SysLib {

// The machine these libraries describe is a PS4 with exactly one local user, logged in when the
// game starts and never logged out, holding the first controller. This is the id the PS4 gives the
// first user created on a console; every library that takes a user id checks against it.
inline constexpr s32 kLocalUserId = 0x10000000;
inline constexpr s32 kInvalidUserId = -1;
inline constexpr s32 kSystemUserId = 0xFF; // "the system" in calls that accept it instead of a user

// --- Common dialog state shared by the dialog libraries -------------------------------------------
// The PS4 shows one "common dialog" (message, error, save data...) at a time, and each dialog
// library refuses to start before libSceCommonDialog was initialised. These two cells are that
// shared state; everything else about a dialog lives in its own file.
inline std::atomic<bool> g_common_dialog_initialized{false};
// Name of the dialog library that currently holds the screen ("msg", "savedata"), or null.
inline std::atomic<const char*> g_common_dialog_owner{nullptr};

// Status values every dialog library reports.
enum DialogStatus : s32 {
    kDialogNone = 0,        // library not initialised
    kDialogInitialized = 1, // ready, nothing shown
    kDialogRunning = 2,     // on screen
    kDialogFinished = 3,    // closed; the result can be read
};

// Error codes of the common dialog family (facility 0x80B8), used by the message and save data
// dialogs.
inline constexpr s32 kDialogErrNotSystemInitialized = static_cast<s32>(0x80B80001);
inline constexpr s32 kDialogErrAlreadySystemInitialized = static_cast<s32>(0x80B80002);
inline constexpr s32 kDialogErrNotInitialized = static_cast<s32>(0x80B80003);
inline constexpr s32 kDialogErrAlreadyInitialized = static_cast<s32>(0x80B80004);
inline constexpr s32 kDialogErrNotFinished = static_cast<s32>(0x80B80005);
inline constexpr s32 kDialogErrInvalidState = static_cast<s32>(0x80B80006);
inline constexpr s32 kDialogErrBusy = static_cast<s32>(0x80B80008);
inline constexpr s32 kDialogErrParamInvalid = static_cast<s32>(0x80B8000A);
inline constexpr s32 kDialogErrArgNull = static_cast<s32>(0x80B8000D);

// Header every dialog parameter block starts with. `magic` is the low 32 bits of the block's own
// address plus kDialogMagicBase (the SDK's initialiser computes it; the system checks it).
struct DialogBaseParam {
    u64 size; // of this header: 0x30
    u8 reserved[36];
    u32 magic;
};
static_assert(sizeof(DialogBaseParam) == 0x30);
inline constexpr u32 kDialogMagicBase = 0xC0D1A109;

inline bool DialogMagicOk(const DialogBaseParam* base) {
    return base->size == sizeof(DialogBaseParam) &&
           base->magic == static_cast<u32>(reinterpret_cast<u64>(base)) + kDialogMagicBase;
}

// Microseconds on a monotonic clock that starts near zero when the program starts using it.
inline u64 NowMicros() {
    using Clock = std::chrono::steady_clock;
    static const Clock::time_point start = Clock::now();
    return static_cast<u64>(
        std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - start).count());
}

// Fixed-capacity table of small objects addressed by integer ids, usable from several game threads.
// Ids are first_id .. first_id + Capacity - 1. A freed id is not handed out again until the table
// has gone round, so a stale handle kept by the game is rejected instead of hitting a new object.
template <typename T, int Capacity>
class IdTable {
public:
    explicit IdTable(s32 first_id) : first_id_(first_id) {}

    // Stores a copy of `value` and returns its id, or -1 when every slot is taken.
    s32 Add(const T& value) {
        std::lock_guard lock(mutex_);
        for (int n = 0; n < Capacity; ++n) {
            const int i = (next_ + n) % Capacity;
            if (!used_[i]) {
                used_[i] = true;
                items_[i] = value;
                next_ = (i + 1) % Capacity;
                ++count_;
                return first_id_ + i;
            }
        }
        return -1;
    }

    // Frees the id. Returns false when it is not live; `removed` (optional) receives the object.
    bool Remove(s32 id, T* removed = nullptr) {
        std::lock_guard lock(mutex_);
        const int i = Index(id);
        if (i < 0) {
            return false;
        }
        if (removed) {
            *removed = items_[i];
        }
        used_[i] = false;
        items_[i] = T{};
        --count_;
        return true;
    }

    // Copies the object out. Returns false when the id is not live.
    bool Get(s32 id, T* out) const {
        std::lock_guard lock(mutex_);
        const int i = Index(id);
        if (i < 0) {
            return false;
        }
        *out = items_[i];
        return true;
    }

    bool Contains(s32 id) const {
        std::lock_guard lock(mutex_);
        return Index(id) >= 0;
    }

    // Runs fn(T&) on the live object with the table locked (fn must not block or call back into the
    // table). Returns false when the id is not live.
    template <typename Fn>
    bool With(s32 id, Fn&& fn) {
        std::lock_guard lock(mutex_);
        const int i = Index(id);
        if (i < 0) {
            return false;
        }
        fn(items_[i]);
        return true;
    }

    // Runs fn(id, T&) on every live object, table locked.
    template <typename Fn>
    void ForEach(Fn&& fn) {
        std::lock_guard lock(mutex_);
        for (int i = 0; i < Capacity; ++i) {
            if (used_[i]) {
                fn(first_id_ + i, items_[i]);
            }
        }
    }

    // Frees everything; returns how many objects were live.
    int Clear() {
        std::lock_guard lock(mutex_);
        const int n = count_;
        for (int i = 0; i < Capacity; ++i) {
            used_[i] = false;
            items_[i] = T{};
        }
        count_ = 0;
        return n;
    }

    int Count() const {
        std::lock_guard lock(mutex_);
        return count_;
    }

private:
    int Index(s32 id) const {
        const s64 i = static_cast<s64>(id) - first_id_;
        return (i >= 0 && i < Capacity && used_[i]) ? static_cast<int>(i) : -1;
    }

    mutable std::mutex mutex_;
    s32 first_id_;
    int next_ = 0;
    int count_ = 0;
    bool used_[Capacity] = {};
    T items_[Capacity] = {};
};

} // namespace SysLib

// Logs a call from the game: the first time this statement runs at Info (so a normal run shows which
// system functions the game used, once each), every later time at Debug.
#define SYSLIB_CALL(channel, ...)                                                                  \
    do {                                                                                           \
        static std::atomic_flag syslib_seen_;                                                      \
        if (!syslib_seen_.test_and_set(std::memory_order_relaxed)) {                               \
            LOG_INFO(channel, __VA_ARGS__);                                                        \
        } else {                                                                                   \
            LOG_DEBUG(channel, __VA_ARGS__);                                                       \
        }                                                                                          \
    } while (0)

// Logs at Warn the first time this statement runs and at Debug afterwards: for unsupported cases
// that the game may hit every frame.
#define SYSLIB_WARN_ONCE(channel, ...)                                                             \
    do {                                                                                           \
        static std::atomic_flag syslib_warned_;                                                    \
        if (!syslib_warned_.test_and_set(std::memory_order_relaxed)) {                             \
            LOG_WARN(channel, __VA_ARGS__);                                                        \
        } else {                                                                                   \
            LOG_DEBUG(channel, __VA_ARGS__);                                                       \
        }                                                                                          \
    } while (0)
