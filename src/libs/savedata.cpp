// SPDX-License-Identifier: GPL-3.0-or-later
// libSceSaveData: the game's save files. A save is a named directory ("infamousssAuto0") that the
// game first has to mount; the PS4 then makes it reachable as "/savedata0", "/savedata1"... and the
// game reads and writes ordinary files there until it unmounts it.
//
// Saves live on the host under <user_dir>\savedata\<title id>\<directory name>\, the same layout
// the test saves in local\test-saves use. Mounting routes "/savedataN" to the save's folder through
// the file-system layer (Vfs::Mount).
#include <windows.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

#include "base/log.h"
#include "base/types.h"
#include "core/runtime.h"
#include "hle/hle.h"
#include "kernel/vfs.h"
#include "libs/syslib_util.h"

namespace {

constexpr char kChannel[] = "lib.savedata";

// Error codes of the library (facility 0x809F).
constexpr s32 kErrParameter = static_cast<s32>(0x809F0000);
constexpr s32 kErrNotInitialized = static_cast<s32>(0x809F0001);
constexpr s32 kErrBusy = static_cast<s32>(0x809F0003);
constexpr s32 kErrNotMounted = static_cast<s32>(0x809F0004);
constexpr s32 kErrExists = static_cast<s32>(0x809F0007);
constexpr s32 kErrNotFound = static_cast<s32>(0x809F0008);
constexpr s32 kErrInternal = static_cast<s32>(0x809F000B);
constexpr s32 kErrMountFull = static_cast<s32>(0x809F000C);
constexpr s32 kErrBadMounted = static_cast<s32>(0x809F000D);
constexpr s32 kErrInvalidLoginUser = static_cast<s32>(0x809F0011);

// The game this program runs; saves are filed under the title id.
constexpr char kTitleId[] = "CUSA00004";

constexpr int kDirNameSize = 32;
constexpr int kTitleIdSize = 10;
constexpr int kMountPointSize = 16;
constexpr int kMaxMounts = 16;

// Mount mode bits.
constexpr u32 kModeReadOnly = 1 << 0;
constexpr u32 kModeReadWrite = 1 << 1;
constexpr u32 kModeCreate = 1 << 2;      // the save must not exist yet
constexpr u32 kModeDestructOff = 1 << 3;
constexpr u32 kModeCopyIcon = 1 << 4;
constexpr u32 kModeCreate2 = 1 << 5;     // create when missing, open when present
constexpr u32 kMountStatusCreated = 1;

struct TitleId {
    char data[kTitleIdSize];
    char padding[6];
};
static_assert(sizeof(TitleId) == 16);

struct DirName {
    char data[kDirNameSize];
};
static_assert(sizeof(DirName) == 32);

struct MountPoint {
    char data[kMountPointSize];
};
static_assert(sizeof(MountPoint) == 16);

// SceSaveDataParam: the texts the system's save list shows for a save.
struct Param {
    char title[128];
    char sub_title[128];
    char detail[1024];
    u32 user_param;
    u32 padding;
    s64 mtime; // seconds since 1970
    u8 reserved[32];
};
static_assert(sizeof(Param) == 0x530);
static_assert(offsetof(Param, user_param) == 0x500);
static_assert(offsetof(Param, mtime) == 0x508);

struct Mount2 {
    s32 user_id;
    u32 padding;
    const DirName* dir_name;
    u64 blocks; // size of the save in 32 KiB blocks
    u32 mount_mode;
    u8 reserved[32];
    u32 padding2;
};
static_assert(sizeof(Mount2) == 0x40);
static_assert(offsetof(Mount2, dir_name) == 0x08);
static_assert(offsetof(Mount2, blocks) == 0x10);
static_assert(offsetof(Mount2, mount_mode) == 0x18);

struct MountResult {
    MountPoint mount_point;
    u64 required_blocks; // filled when there is not enough free space
    u32 unused;
    u32 mount_status;
    u8 reserved[28];
    u32 padding;
};
static_assert(sizeof(MountResult) == 0x40);
static_assert(offsetof(MountResult, required_blocks) == 0x10);
static_assert(offsetof(MountResult, mount_status) == 0x1C);

struct Delete {
    s32 user_id;
    u32 padding;
    const TitleId* title_id;
    const DirName* dir_name;
    u32 unused;
    u8 reserved[32];
    u32 padding2;
};
static_assert(sizeof(Delete) == 0x40);
static_assert(offsetof(Delete, dir_name) == 0x10);

struct Icon {
    void* buffer;
    u64 buffer_size;
    u64 data_size;
    u8 reserved[32];
};
static_assert(sizeof(Icon) == 0x38);

enum SortKey : u32 { kSortDirName = 0, kSortUserParam = 1, kSortBlocks = 2, kSortMtime = 3, kSortFreeBlocks = 5 };
enum SortOrder : u32 { kOrderAscent = 0, kOrderDescent = 1 };

struct DirNameSearchCond {
    s32 user_id;
    u32 padding;
    const TitleId* title_id; // null = the running game
    const DirName* dir_name; // pattern: '%' any text, '_' any one character; null or empty = all
    u32 key;
    u32 order;
    u8 reserved[32];
};
static_assert(sizeof(DirNameSearchCond) == 0x40);
static_assert(offsetof(DirNameSearchCond, dir_name) == 0x10);
static_assert(offsetof(DirNameSearchCond, key) == 0x18);

struct SearchInfo {
    u64 blocks;
    u64 free_blocks;
    u8 reserved[32];
};
static_assert(sizeof(SearchInfo) == 0x30);

struct DirNameSearchResult {
    u32 hit_num; // saves that match
    u32 padding;
    DirName* dir_names; // room for dir_names_num entries, supplied by the game
    u32 dir_names_num;
    u32 set_num;        // entries written
    Param* params;      // optional, same count
    SearchInfo* infos;  // optional, same count
    u8 reserved[12];
    u32 padding2;
};
static_assert(sizeof(DirNameSearchResult) == 0x38);
static_assert(offsetof(DirNameSearchResult, dir_names) == 0x08);
static_assert(offsetof(DirNameSearchResult, dir_names_num) == 0x10);
static_assert(offsetof(DirNameSearchResult, set_num) == 0x14);
static_assert(offsetof(DirNameSearchResult, params) == 0x18);
static_assert(offsetof(DirNameSearchResult, infos) == 0x20);

enum ParamType : u32 { kParamAll = 0, kParamTitle = 1, kParamSubTitle = 2, kParamDetail = 3, kParamUserParam = 4 };

// --- host side ----------------------------------------------------------------------------------

// Makes the game path `mount_point` ("/savedata0") lead to the host folder `host_dir`.
bool AttachMountPoint(const char* mount_point, const std::wstring& host_dir, bool read_only) {
    return Vfs::Mount(mount_point, host_dir, read_only);
}
void DetachMountPoint(const char* mount_point) {
    Vfs::Unmount(mount_point);
}

// Copies a fixed-size, possibly unterminated field into a string.
std::string FieldToString(const char* field, int size) {
    int n = 0;
    while (n < size && field[n] != '\0') {
        ++n;
    }
    return std::string(field, n);
}

// Directory and title names become host path components: letters, digits, '-', '_' and '.' only,
// never "." or "..". A search pattern may also hold the wildcards.
bool IsSafeName(const std::string& name, bool allow_wildcards) {
    if (name.empty() || name == "." || name == "..") {
        return false;
    }
    for (const char c : name) {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                        c == '-' || c == '_' || c == '.' || (allow_wildcards && c == '%');
        if (!ok) {
            return false;
        }
    }
    return true;
}

std::wstring Widen(const std::string& ascii) {
    return std::wstring(ascii.begin(), ascii.end());
}

// <user_dir>\savedata\<title id>, or empty when no user folder is configured.
std::wstring TitleRoot(const std::string& title_id) {
    const std::wstring& user_dir = Config::Get().user_dir;
    if (user_dir.empty()) {
        return {};
    }
    return user_dir + L"\\savedata\\" + Widen(title_id);
}

bool DirectoryExists(const std::wstring& path) {
    const DWORD attr = GetFileAttributesW(path.c_str());
    return attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY);
}

// Creates a directory and its missing parents.
bool CreateDirectories(const std::wstring& path) {
    if (DirectoryExists(path)) {
        return true;
    }
    const size_t slash = path.find_last_of(L'\\');
    if (slash != std::wstring::npos && slash > 2 && !CreateDirectories(path.substr(0, slash))) {
        return false;
    }
    return CreateDirectoryW(path.c_str(), nullptr) || GetLastError() == ERROR_ALREADY_EXISTS;
}

// Removes a directory with everything in it. Links are removed, never followed.
bool RemoveTree(const std::wstring& path, int depth = 0) {
    if (depth > 16) {
        return false;
    }
    WIN32_FIND_DATAW fd;
    const HANDLE find = FindFirstFileW((path + L"\\*").c_str(), &fd);
    bool ok = true;
    if (find != INVALID_HANDLE_VALUE) {
        do {
            const std::wstring name = fd.cFileName;
            if (name == L"." || name == L"..") {
                continue;
            }
            const std::wstring child = path + L"\\" + name;
            const bool is_dir = fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY;
            const bool is_link = fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT;
            if (is_dir && !is_link) {
                ok &= RemoveTree(child, depth + 1);
            } else if (is_dir) {
                ok &= RemoveDirectoryW(child.c_str()) != 0;
            } else {
                if (fd.dwFileAttributes & FILE_ATTRIBUTE_READONLY) {
                    SetFileAttributesW(child.c_str(), FILE_ATTRIBUTE_NORMAL);
                }
                ok &= DeleteFileW(child.c_str()) != 0;
            }
        } while (FindNextFileW(find, &fd));
        FindClose(find);
    }
    return RemoveDirectoryW(path.c_str()) != 0 && ok;
}

// Case-insensitive match of a save directory name against a search pattern.
bool MatchPattern(const char* text, const char* pattern) {
    if (*pattern == '\0') {
        return *text == '\0';
    }
    if (*pattern == '%') {
        for (const char* t = text;; ++t) {
            if (MatchPattern(t, pattern + 1)) {
                return true;
            }
            if (*t == '\0') {
                return false;
            }
        }
    }
    if (*text == '\0') {
        return false;
    }
    const auto lower = [](char c) { return (c >= 'A' && c <= 'Z') ? static_cast<char>(c + 32) : c; };
    if (*pattern != '_' && lower(*pattern) != lower(*text)) {
        return false;
    }
    return MatchPattern(text + 1, pattern + 1);
}

struct FoundSave {
    std::string name;
    u64 mtime_filetime = 0; // when the save was last written, 100 ns units since 1601 (NewestWrite)
};

// When a save was last written: the newest last-write time of the files in its directory (its
// sub-directories too). Not the directory's own time: Windows changes that only when entries are
// added or removed, not when the game writes over its save file, and a copied save directory gets
// the time of the copy while its files keep theirs. 0 if it holds no file.
u64 NewestWrite(const std::wstring& folder) {
    u64 newest = 0;
    WIN32_FIND_DATAW fd;
    const HANDLE find = FindFirstFileW((folder + L"\\*").c_str(), &fd);
    if (find == INVALID_HANDLE_VALUE) {
        return 0;
    }
    do {
        if (std::wcscmp(fd.cFileName, L".") == 0 || std::wcscmp(fd.cFileName, L"..") == 0) {
            continue;
        }
        u64 time = 0;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            time = NewestWrite(folder + L"\\" + fd.cFileName);
        } else {
            time = (static_cast<u64>(fd.ftLastWriteTime.dwHighDateTime) << 32) | fd.ftLastWriteTime.dwLowDateTime;
        }
        newest = time > newest ? time : newest;
    } while (FindNextFileW(find, &fd));
    FindClose(find);
    return newest;
}

s64 FileTimeToUnix(u64 filetime) {
    constexpr u64 kUnixEpoch = 116444736000000000ull;
    return filetime < kUnixEpoch ? 0 : static_cast<s64>((filetime - kUnixEpoch) / 10'000'000);
}

// Every save directory of a title whose name matches the pattern (empty pattern = all).
std::vector<FoundSave> ListSaves(const std::string& title_id, const std::string& pattern) {
    std::vector<FoundSave> saves;
    const std::wstring root = TitleRoot(title_id);
    if (root.empty()) {
        return saves;
    }
    WIN32_FIND_DATAW fd;
    const HANDLE find = FindFirstFileW((root + L"\\*").c_str(), &fd);
    if (find == INVALID_HANDLE_VALUE) {
        return saves;
    }
    do {
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) {
            continue;
        }
        std::string name;
        bool ascii = true;
        for (const wchar_t* c = fd.cFileName; *c; ++c) {
            ascii &= *c < 0x80;
            name.push_back(static_cast<char>(*c));
        }
        if (!ascii || !IsSafeName(name, false) || name.size() >= kDirNameSize ||
            name.rfind("sce_", 0) == 0) {
            continue;
        }
        if (!pattern.empty() && !MatchPattern(name.c_str(), pattern.c_str())) {
            continue;
        }
        FoundSave save;
        save.name = name;
        save.mtime_filetime = NewestWrite(root + L"\\" + fd.cFileName);
        if (save.mtime_filetime == 0) { // an empty save directory: its own time
            save.mtime_filetime = (static_cast<u64>(fd.ftLastWriteTime.dwHighDateTime) << 32) |
                                  fd.ftLastWriteTime.dwLowDateTime;
        }
        saves.push_back(save);
    } while (FindNextFileW(find, &fd));
    FindClose(find);
    return saves;
}

// --- state --------------------------------------------------------------------------------------

struct MountSlot {
    bool used = false;
    bool read_only = false;
    std::string dir_name;
    std::string mount_point; // "/savedataN"
    std::wstring host_dir;
};

std::mutex g_mutex;
bool g_initialized = false;
MountSlot g_mounts[kMaxMounts];

MountSlot* FindMount(const MountPoint* mount_point) {
    const std::string wanted = FieldToString(mount_point->data, kMountPointSize);
    for (MountSlot& slot : g_mounts) {
        if (slot.used && slot.mount_point == wanted) {
            return &slot;
        }
    }
    return nullptr;
}

// --- functions the game calls -------------------------------------------------------------------

// sceSaveDataInitialize3: starts the library. The parameter is reserved (null).
PS4_ABI s32 sceSaveDataInitialize3(const void* param) {
    std::lock_guard lock(g_mutex);
    LOG_INFO(kChannel, "sceSaveDataInitialize3(param=%p); saves under <user_dir>\\savedata\\%s%s",
             param, kTitleId, Config::Get().user_dir.empty() ? " (no user_dir configured!)" : "");
    g_initialized = true;
    return 0;
}
HLE_FUNCTION("libSceSaveData", "sceSaveDataInitialize3", sceSaveDataInitialize3);

// sceSaveDataTerminate: stops the library; refused while a save is mounted.
PS4_ABI s32 sceSaveDataTerminate() {
    std::lock_guard lock(g_mutex);
    if (!g_initialized) {
        LOG_WARN(kChannel, "sceSaveDataTerminate: library not initialised");
        return kErrNotInitialized;
    }
    for (const MountSlot& slot : g_mounts) {
        if (slot.used) {
            LOG_WARN(kChannel, "sceSaveDataTerminate: \"%s\" is still mounted", slot.dir_name.c_str());
            return kErrBusy;
        }
    }
    LOG_INFO(kChannel, "sceSaveDataTerminate()");
    g_initialized = false;
    return 0;
}
HLE_FUNCTION("libSceSaveData", "sceSaveDataTerminate", sceSaveDataTerminate);

// sceSaveDataDirNameSearch: lists the user's saves whose directory name matches a pattern, sorted.
// Sorting by name and by modification time is implemented; the other keys fall back to the name.
// `params` and `infos`, when the game asks for them, get the modification time only: the texts
// stored in a save's sce_sys\param.sfo are not read yet.
PS4_ABI s32 sceSaveDataDirNameSearch(const DirNameSearchCond* cond, DirNameSearchResult* result) {
    std::lock_guard lock(g_mutex);
    if (!g_initialized) {
        LOG_WARN(kChannel, "sceSaveDataDirNameSearch: library not initialised");
        return kErrNotInitialized;
    }
    if (!cond || !result || cond->key > kSortFreeBlocks || cond->order > kOrderDescent) {
        LOG_WARN(kChannel, "sceSaveDataDirNameSearch: invalid parameter");
        return kErrParameter;
    }
    if (cond->user_id != SysLib::kLocalUserId) {
        LOG_WARN(kChannel, "sceSaveDataDirNameSearch: user 0x%x is not logged in", cond->user_id);
        return kErrInvalidLoginUser;
    }
    const std::string title =
        cond->title_id ? FieldToString(cond->title_id->data, kTitleIdSize) : std::string(kTitleId);
    const std::string pattern =
        cond->dir_name ? FieldToString(cond->dir_name->data, kDirNameSize) : std::string();
    if (!IsSafeName(title, false) || (!pattern.empty() && !IsSafeName(pattern, true))) {
        LOG_WARN(kChannel, "sceSaveDataDirNameSearch: unusable title \"%s\" or pattern \"%s\"",
                 title.c_str(), pattern.c_str());
        return kErrParameter;
    }

    std::vector<FoundSave> saves = ListSaves(title, pattern);
    if (cond->key == kSortMtime) {
        std::stable_sort(saves.begin(), saves.end(), [](const FoundSave& a, const FoundSave& b) {
            return a.mtime_filetime < b.mtime_filetime;
        });
    } else {
        if (cond->key != kSortDirName) {
            LOG_WARN(kChannel, "sceSaveDataDirNameSearch: sort key %u not implemented, sorting by name",
                     cond->key);
        }
        std::stable_sort(saves.begin(), saves.end(),
                         [](const FoundSave& a, const FoundSave& b) { return a.name < b.name; });
    }
    if (cond->order == kOrderDescent) {
        std::reverse(saves.begin(), saves.end());
    }

    const u32 hits = static_cast<u32>(saves.size());
    const u32 written = result->dir_names ? std::min(hits, result->dir_names_num) : 0;
    for (u32 i = 0; i < written; ++i) {
        std::memset(&result->dir_names[i], 0, sizeof(DirName));
        std::memcpy(result->dir_names[i].data, saves[i].name.data(), saves[i].name.size());
        if (result->params) {
            std::memset(&result->params[i], 0, sizeof(Param));
            result->params[i].mtime = FileTimeToUnix(saves[i].mtime_filetime);
        }
        if (result->infos) {
            std::memset(&result->infos[i], 0, sizeof(SearchInfo));
        }
    }
    if (written && (result->params || result->infos)) {
        SYSLIB_WARN_ONCE(kChannel, "sceSaveDataDirNameSearch: save texts and sizes requested; only "
                                   "the modification time is filled in");
    }
    result->hit_num = hits;
    result->set_num = written;
    SYSLIB_CALL(kChannel, "sceSaveDataDirNameSearch(pattern=\"%s\", key=%u, order=%u, room=%u) -> %u found",
                pattern.c_str(), cond->key, cond->order, result->dir_names_num, hits);
    return 0;
}
HLE_FUNCTION("libSceSaveData", "sceSaveDataDirNameSearch", sceSaveDataDirNameSearch);

// sceSaveDataMount2: mounts a save (creating it when the mode says so) and returns the path it is
// reachable under. A missing save without a create bit fails with "not found", an existing one
// with the plain create bit fails with "exists": both as on the PS4.
PS4_ABI s32 sceSaveDataMount2(const Mount2* mount, MountResult* result) {
    std::lock_guard lock(g_mutex);
    if (!g_initialized) {
        LOG_WARN(kChannel, "sceSaveDataMount2: library not initialised");
        return kErrNotInitialized;
    }
    if (!mount || !result || !mount->dir_name) {
        LOG_WARN(kChannel, "sceSaveDataMount2: invalid parameter");
        return kErrParameter;
    }
    if (mount->user_id != SysLib::kLocalUserId) {
        LOG_WARN(kChannel, "sceSaveDataMount2: user 0x%x is not logged in", mount->user_id);
        return kErrInvalidLoginUser;
    }
    const std::string name = FieldToString(mount->dir_name->data, kDirNameSize);
    if (!IsSafeName(name, false) || name.size() >= kDirNameSize) {
        LOG_WARN(kChannel, "sceSaveDataMount2: unusable directory name \"%s\"", name.c_str());
        return kErrParameter;
    }
    const u32 mode = mount->mount_mode;
    const bool create = mode & kModeCreate;
    const bool create_if_missing = mode & kModeCreate2;
    const bool read_only = (mode & kModeReadOnly) && !(mode & kModeReadWrite);

    MountSlot* free_slot = nullptr;
    int free_index = -1;
    for (int i = 0; i < kMaxMounts; ++i) {
        if (g_mounts[i].used && g_mounts[i].dir_name == name) {
            LOG_WARN(kChannel, "sceSaveDataMount2: \"%s\" is already mounted", name.c_str());
            return kErrBusy;
        }
        if (!g_mounts[i].used && !free_slot) {
            free_slot = &g_mounts[i];
            free_index = i;
        }
    }
    if (!free_slot) {
        LOG_WARN(kChannel, "sceSaveDataMount2: all %d mount points are in use", kMaxMounts);
        return kErrMountFull;
    }

    const std::wstring root = TitleRoot(kTitleId);
    const std::wstring host_dir = root.empty() ? std::wstring() : root + L"\\" + Widen(name);
    const bool exists = !host_dir.empty() && DirectoryExists(host_dir);
    if (!exists && !create && !create_if_missing) {
        LOG_INFO(kChannel, "sceSaveDataMount2(\"%s\", mode=0x%x) -> not found", name.c_str(), mode);
        return kErrNotFound;
    }
    if (exists && create) {
        LOG_INFO(kChannel, "sceSaveDataMount2(\"%s\", mode=0x%x) -> exists already", name.c_str(), mode);
        return kErrExists;
    }
    if (host_dir.empty()) {
        LOG_WARN(kChannel, "sceSaveDataMount2(\"%s\"): no user_dir configured, cannot create saves",
                 name.c_str());
        return kErrInternal;
    }
    if (!exists && !CreateDirectories(host_dir + L"\\sce_sys")) {
        LOG_WARN(kChannel, "sceSaveDataMount2(\"%s\"): cannot create the save folder (error %lu)",
                 name.c_str(), GetLastError());
        return kErrInternal;
    }
    char mount_point[kMountPointSize];
    std::snprintf(mount_point, sizeof(mount_point), "/savedata%d", free_index);
    if (!AttachMountPoint(mount_point, host_dir, read_only)) {
        if (!exists) {
            RemoveTree(host_dir); // leave nothing half-made behind
        }
        LOG_WARN(kChannel, "sceSaveDataMount2(\"%s\", mode=0x%x, blocks=%llu): the file-system "
                           "layer refused the mount point -> internal error",
                 name.c_str(), mode, static_cast<unsigned long long>(mount->blocks));
        return kErrInternal;
    }
    free_slot->used = true;
    free_slot->read_only = read_only;
    free_slot->dir_name = name;
    free_slot->mount_point = mount_point;
    free_slot->host_dir = host_dir;
    std::memset(result, 0, sizeof(*result));
    std::memcpy(result->mount_point.data, mount_point, std::strlen(mount_point));
    result->mount_status = (!exists && create_if_missing) ? kMountStatusCreated : 0;
    LOG_INFO(kChannel, "sceSaveDataMount2(\"%s\", mode=0x%x, blocks=%llu) -> %s%s", name.c_str(),
             mode, static_cast<unsigned long long>(mount->blocks), mount_point,
             exists ? "" : " (created)");
    if (mode & (kModeDestructOff | kModeCopyIcon)) {
        LOG_WARN(kChannel, "sceSaveDataMount2: mode bits 0x%x have no effect here",
                 mode & (kModeDestructOff | kModeCopyIcon));
    }
    return 0;
}
HLE_FUNCTION("libSceSaveData", "sceSaveDataMount2", sceSaveDataMount2);

// sceSaveDataUmount: unmounts a save.
PS4_ABI s32 sceSaveDataUmount(const MountPoint* mount_point) {
    std::lock_guard lock(g_mutex);
    if (!g_initialized) {
        LOG_WARN(kChannel, "sceSaveDataUmount: library not initialised");
        return kErrNotInitialized;
    }
    if (!mount_point) {
        LOG_WARN(kChannel, "sceSaveDataUmount: null mount point");
        return kErrParameter;
    }
    MountSlot* slot = FindMount(mount_point);
    if (!slot) {
        LOG_WARN(kChannel, "sceSaveDataUmount: \"%s\" is not a mounted save",
                 FieldToString(mount_point->data, kMountPointSize).c_str());
        return kErrNotFound;
    }
    DetachMountPoint(slot->mount_point.c_str());
    LOG_INFO(kChannel, "sceSaveDataUmount(%s): \"%s\"", slot->mount_point.c_str(),
             slot->dir_name.c_str());
    *slot = MountSlot{};
    return 0;
}
HLE_FUNCTION("libSceSaveData", "sceSaveDataUmount", sceSaveDataUmount);

// sceSaveDataDelete: deletes a save that is not mounted. Deleting a save that does not exist
// succeeds.
PS4_ABI s32 sceSaveDataDelete(const Delete* del) {
    std::lock_guard lock(g_mutex);
    if (!g_initialized) {
        LOG_WARN(kChannel, "sceSaveDataDelete: library not initialised");
        return kErrNotInitialized;
    }
    if (!del || !del->dir_name) {
        LOG_WARN(kChannel, "sceSaveDataDelete: invalid parameter");
        return kErrParameter;
    }
    if (del->user_id != SysLib::kLocalUserId) {
        LOG_WARN(kChannel, "sceSaveDataDelete: user 0x%x is not logged in", del->user_id);
        return kErrInvalidLoginUser;
    }
    const std::string name = FieldToString(del->dir_name->data, kDirNameSize);
    if (!IsSafeName(name, false)) {
        LOG_WARN(kChannel, "sceSaveDataDelete: unusable directory name \"%s\"", name.c_str());
        return kErrParameter;
    }
    for (const MountSlot& slot : g_mounts) {
        if (slot.used && slot.dir_name == name) {
            LOG_WARN(kChannel, "sceSaveDataDelete: \"%s\" is mounted", name.c_str());
            return kErrBusy;
        }
    }
    const std::wstring root = TitleRoot(kTitleId);
    const std::wstring host_dir = root.empty() ? std::wstring() : root + L"\\" + Widen(name);
    if (host_dir.empty() || !DirectoryExists(host_dir)) {
        LOG_INFO(kChannel, "sceSaveDataDelete(\"%s\"): no such save, nothing to do", name.c_str());
        return 0;
    }
    if (!RemoveTree(host_dir)) {
        LOG_WARN(kChannel, "sceSaveDataDelete(\"%s\"): could not remove the folder (error %lu)",
                 name.c_str(), GetLastError());
        return kErrInternal;
    }
    LOG_INFO(kChannel, "sceSaveDataDelete(\"%s\"): deleted", name.c_str());
    return 0;
}
HLE_FUNCTION("libSceSaveData", "sceSaveDataDelete", sceSaveDataDelete);

// sceSaveDataSetParam: sets the texts the system shows for a mounted save (title, subtitle,
// detail) or its user parameter. Checked and logged; not written to the save's param.sfo yet.
PS4_ABI s32 sceSaveDataSetParam(const MountPoint* mount_point, u32 param_type, const void* buffer,
                                u64 buffer_size) {
    std::lock_guard lock(g_mutex);
    if (!g_initialized) {
        LOG_WARN(kChannel, "sceSaveDataSetParam: library not initialised");
        return kErrNotInitialized;
    }
    if (!mount_point || !buffer || param_type > kParamUserParam) {
        LOG_WARN(kChannel, "sceSaveDataSetParam: invalid parameter (type %u)", param_type);
        return kErrParameter;
    }
    const MountSlot* slot = FindMount(mount_point);
    if (!slot) {
        LOG_WARN(kChannel, "sceSaveDataSetParam: \"%s\" is not a mounted save",
                 FieldToString(mount_point->data, kMountPointSize).c_str());
        return kErrNotMounted;
    }
    if (slot->read_only) {
        LOG_WARN(kChannel, "sceSaveDataSetParam: \"%s\" is mounted read-only", slot->dir_name.c_str());
        return kErrBadMounted;
    }
    if (param_type == kParamAll && buffer_size >= sizeof(Param)) {
        const Param* p = static_cast<const Param*>(buffer);
        LOG_WARN(kChannel, "sceSaveDataSetParam(\"%s\"): title \"%.127s\", subtitle \"%.127s\" "
                           "accepted but not stored",
                 slot->dir_name.c_str(), p->title, p->sub_title);
    } else {
        LOG_WARN(kChannel, "sceSaveDataSetParam(\"%s\", type=%u, size=%llu) accepted but not stored",
                 slot->dir_name.c_str(), param_type, static_cast<unsigned long long>(buffer_size));
    }
    return 0;
}
HLE_FUNCTION("libSceSaveData", "sceSaveDataSetParam", sceSaveDataSetParam);

// sceSaveDataSaveIcon: stores the picture (PNG) the system shows for a mounted save, as
// sce_sys\icon0.png inside the save.
PS4_ABI s32 sceSaveDataSaveIcon(const MountPoint* mount_point, const Icon* icon) {
    std::lock_guard lock(g_mutex);
    if (!g_initialized) {
        LOG_WARN(kChannel, "sceSaveDataSaveIcon: library not initialised");
        return kErrNotInitialized;
    }
    if (!mount_point || !icon || !icon->buffer) {
        LOG_WARN(kChannel, "sceSaveDataSaveIcon: invalid parameter");
        return kErrParameter;
    }
    const MountSlot* slot = FindMount(mount_point);
    if (!slot) {
        LOG_WARN(kChannel, "sceSaveDataSaveIcon: \"%s\" is not a mounted save",
                 FieldToString(mount_point->data, kMountPointSize).c_str());
        return kErrNotMounted;
    }
    if (slot->read_only) {
        LOG_WARN(kChannel, "sceSaveDataSaveIcon: \"%s\" is mounted read-only", slot->dir_name.c_str());
        return kErrBadMounted;
    }
    const u64 size = std::min(icon->buffer_size, icon->data_size);
    if (size > 0x1000000) {
        LOG_WARN(kChannel, "sceSaveDataSaveIcon: icon of %llu bytes refused",
                 static_cast<unsigned long long>(size));
        return kErrParameter;
    }
    const std::wstring sys_dir = slot->host_dir + L"\\sce_sys";
    bool ok = CreateDirectories(sys_dir);
    if (ok) {
        const HANDLE file = CreateFileW((sys_dir + L"\\icon0.png").c_str(), GENERIC_WRITE, 0, nullptr,
                                        CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        ok = file != INVALID_HANDLE_VALUE;
        if (ok) {
            DWORD done = 0;
            ok = WriteFile(file, icon->buffer, static_cast<DWORD>(size), &done, nullptr) && done == size;
            CloseHandle(file);
        }
    }
    if (!ok) {
        LOG_WARN(kChannel, "sceSaveDataSaveIcon(\"%s\"): could not write the icon (error %lu)",
                 slot->dir_name.c_str(), GetLastError());
        return kErrInternal;
    }
    LOG_INFO(kChannel, "sceSaveDataSaveIcon(\"%s\"): %llu bytes", slot->dir_name.c_str(),
             static_cast<unsigned long long>(size));
    return 0;
}
HLE_FUNCTION("libSceSaveData", "sceSaveDataSaveIcon", sceSaveDataSaveIcon);

} // namespace
