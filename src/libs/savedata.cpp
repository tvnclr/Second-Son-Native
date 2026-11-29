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
#include "libs/savedata.h"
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
// The copy in use decides it (Runtime::TitleId: CUSA00004 EU, CUSA00223 US; owner, 28/11/2026).
const char* TitleIdText() { return Runtime::TitleId().c_str(); }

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

// Whether a failed FindFirstFileW means only that the folder is not there (as opposed to unreadable).
bool NothingThere(DWORD error) { return error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND; }

// Removes a directory with everything in it. Links are removed, never followed.
bool RemoveTree(const std::wstring& path, int depth = 0) {
    if (depth > 16) {
        return false;
    }
    WIN32_FIND_DATAW fd;
    const HANDLE find = FindFirstFileW((path + L"\\*").c_str(), &fd);
    bool ok = find != INVALID_HANDLE_VALUE || NothingThere(GetLastError());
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

// Copies a directory with everything in it to `to` (made here). Links are left out.
bool CopyTree(const std::wstring& from, const std::wstring& to, int depth = 0) {
    if (depth > 16 || !CreateDirectories(to)) {
        return false;
    }
    WIN32_FIND_DATAW fd;
    const HANDLE find = FindFirstFileW((from + L"\\*").c_str(), &fd);
    // A folder that cannot be read (access denied) is a failed copy, not an empty one; a missing
    // folder has nothing to copy.
    bool ok = find != INVALID_HANDLE_VALUE || NothingThere(GetLastError());
    if (find != INVALID_HANDLE_VALUE) {
        do {
            const std::wstring name = fd.cFileName;
            if (name == L"." || name == L".." || (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) {
                continue;
            }
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                ok &= CopyTree(from + L"\\" + name, to + L"\\" + name, depth + 1);
            } else {
                ok &= CopyFileW((from + L"\\" + name).c_str(), (to + L"\\" + name).c_str(), FALSE) != 0;
            }
        } while (FindNextFileW(find, &fd));
        FindClose(find);
    }
    return ok;
}

// Before the game changes a save (mounted for writing, or deleted), a copy of it as it is goes to
// <user_dir>\savedata-backup\<title id>\<save>\<date and time>, at most one every five minutes per
// save when mounted (`always` for a delete: the save is about to be gone); the newest
// `save_backups` copies are kept. A save the port spoils can be put back by hand. These copies
// are the port's own: the game never sees them.
void BackUp(const std::wstring& host_dir, const std::string& name, bool always = false) {
    const u32 kept = Config::Get().save_backups;
    const std::wstring& user_dir = Config::Get().user_dir;
    if (kept == 0 || user_dir.empty()) {
        return;
    }
    const std::wstring root = user_dir + L"\\savedata-backup\\" + Widen(TitleIdText()) + L"\\" + Widen(name);
    // Earlier copies, oldest first (their names are dates).
    std::vector<std::wstring> copies;
    WIN32_FIND_DATAW fd;
    const HANDLE find = FindFirstFileW((root + L"\\*").c_str(), &fd);
    FILETIME newest{};
    if (find != INVALID_HANDLE_VALUE) {
        do {
            const std::wstring entry = fd.cFileName;
            if (entry != L"." && entry != L".." && (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) &&
                !(fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) {
                copies.push_back(entry);
                if (CompareFileTime(&fd.ftCreationTime, &newest) > 0) {
                    newest = fd.ftCreationTime;
                }
            }
        } while (FindNextFileW(find, &fd));
        FindClose(find);
    }
    std::sort(copies.begin(), copies.end());
    FILETIME now_time;
    GetSystemTimeAsFileTime(&now_time);
    const auto ticks = [](const FILETIME& t) { return (static_cast<u64>(t.dwHighDateTime) << 32) | t.dwLowDateTime; };
    constexpr u64 kFiveMinutes = 5ull * 60 * 10000000; // in 100 ns
    if (!always && !copies.empty() && ticks(now_time) - ticks(newest) < kFiveMinutes) {
        return;
    }
    SYSTEMTIME local;
    GetLocalTime(&local);
    wchar_t time_name[40];
    std::swprintf(time_name, std::size(time_name), L"%04u-%02u-%02u_%02uh%02um%02us", local.wYear, local.wMonth,
                  local.wDay, local.wHour, local.wMinute, local.wSecond);
    // Windows' clock moves in steps of up to 15 ms: a delete right after a mount gets the same time, and
    // must not land in that copy (nor remove it if this one fails). "_2" after the name still sorts later.
    std::wstring stamp = time_name;
    for (int n = 2; GetFileAttributesW((root + L"\\" + stamp).c_str()) != INVALID_FILE_ATTRIBUTES; ++n) {
        stamp = std::wstring(time_name) + L"_" + std::to_wstring(n);
    }
    if (!CopyTree(host_dir, root + L"\\" + stamp)) {
        RemoveTree(root + L"\\" + stamp); // a half-made copy would count as the newest and push good ones out
        LOG_WARN(kChannel, "the copy of save \"%s\" before the game changes it could not be made", name.c_str());
        return;
    }
    copies.push_back(stamp);
    while (copies.size() > kept) {
        RemoveTree(root + L"\\" + copies.front());
        copies.erase(copies.begin());
    }
    LOG_INFO(kChannel, "save \"%s\" copied to savedata-backup\\%s\\%s\\%ls before the game changes it", name.c_str(),
             TitleIdText(), name.c_str(), stamp.c_str());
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

// A save's sce_sys\param.sfo, in the PS4's PSF format, as the system and the legacy build keep it:
// the texts the save list shows (MAINTITLE, SUBTITLE, DETAIL) and the game's number
// (SAVEDATA_LIST_PARAM). A 20-byte header ("\0PSF", version 1.1, where the key table and the data
// table start, the number of values), then per value 16 bytes (key offset u16, format u16:
// 0x0204 text, 0x0404 32-bit number, 0x0004 bytes; length used, length kept, data offset), the
// keys (each ending with a zero), the data (each value takes the length kept).
struct PsfValue {
    u16 format = 0;
    u32 kept = 0;
    std::string bytes;
};
using Psf = std::vector<std::pair<std::string, PsfValue>>;
constexpr u16 kPsfText = 0x0204, kPsfNumber = 0x0404;

std::wstring ParamPath(const std::wstring& save_dir) { return save_dir + L"\\sce_sys\\param.sfo"; }

Psf ReadPsf(const std::wstring& path) {
    Psf psf;
    // FILE_SHARE_DELETE: WritePsf may put a new file in its place while this one reads.
    const HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr,
                                    OPEN_EXISTING, 0, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        return psf;
    }
    std::string data(64 * 1024, '\0');
    DWORD got = 0;
    ReadFile(file, data.data(), static_cast<DWORD>(data.size()), &got, nullptr);
    CloseHandle(file);
    data.resize(got);
    const auto u32_at = [&](size_t at) { u32 v = 0; std::memcpy(&v, data.data() + at, 4); return v; };
    const auto u16_at = [&](size_t at) { u16 v = 0; std::memcpy(&v, data.data() + at, 2); return v; };
    if (data.size() < 20 || u32_at(0) != 0x46535000u) {
        return psf;
    }
    const u32 keys = u32_at(8), values = u32_at(12), count = u32_at(16);
    for (u32 i = 0; i < count && 20 + 16ull * (i + 1) <= data.size(); ++i) {
        const size_t entry = 20 + 16ull * i;
        // In 64 bits, so a damaged offset cannot wrap back into the file; `kept` is the room the
        // value takes in the file, so it cannot be larger than the file (WritePsf reserves it).
        const u64 key_at = u64{keys} + u16_at(entry);
        const u64 used = u32_at(entry + 4), value_at = u64{values} + u32_at(entry + 12);
        const u32 kept = u32_at(entry + 8);
        if (key_at >= data.size() || value_at + used > data.size() || kept > data.size()) {
            break;
        }
        PsfValue value{u16_at(entry + 2), kept, data.substr(value_at, used)};
        psf.emplace_back(std::string(data.c_str() + key_at), std::move(value));
    }
    return psf;
}

bool WritePsf(const std::wstring& path, const Psf& psf) {
    std::string keys, values, entries;
    for (const auto& [key, value] : psf) {
        const u32 header[4] = {static_cast<u32>(keys.size()) | (static_cast<u32>(value.format) << 16),
                               static_cast<u32>(std::min<size_t>(value.bytes.size(), value.kept)), value.kept,
                               static_cast<u32>(values.size())};
        entries.append(reinterpret_cast<const char*>(header), sizeof(header));
        keys.append(key).push_back('\0');
        std::string kept = value.bytes.substr(0, value.kept);
        kept.resize(value.kept, '\0');
        values += kept;
    }
    while (keys.size() % 4 != 0) {
        keys.push_back('\0');
    }
    const u32 head[5] = {0x46535000u, 0x0101u, static_cast<u32>(20 + entries.size()),
                         static_cast<u32>(20 + entries.size() + keys.size()), static_cast<u32>(psf.size())};
    std::string file_data(reinterpret_cast<const char*>(head), sizeof(head));
    file_data += entries + keys + values;
    const std::wstring folder = path.substr(0, path.find_last_of(L'\\'));
    CreateDirectoryW(folder.c_str(), nullptr);
    // Written whole beside the old file, then put in its place in one step: a crash or a full disk
    // halfway leaves the old file as it was, never an empty or cut one.
    const std::wstring temp = path + L".tmp";
    const HANDLE file =
        CreateFileW(temp.c_str(), GENERIC_WRITE | DELETE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        return false;
    }
    DWORD written = 0;
    bool ok = WriteFile(file, file_data.data(), static_cast<DWORD>(file_data.size()), &written, nullptr) &&
              written == file_data.size() && FlushFileBuffers(file);
    bool moved = false;
    if (ok) {
        // The POSIX-style replace works while the save dialog reads the old file (opened with
        // FILE_SHARE_DELETE); MoveFileExW refuses that (access denied), so it is only the fallback
        // for disks without it.
        std::vector<u8> info(sizeof(FILE_RENAME_INFO) + path.size() * sizeof(wchar_t));
        auto* rename = reinterpret_cast<FILE_RENAME_INFO*>(info.data());
        rename->Flags = FILE_RENAME_FLAG_REPLACE_IF_EXISTS | FILE_RENAME_FLAG_POSIX_SEMANTICS;
        rename->FileNameLength = static_cast<DWORD>(path.size() * sizeof(wchar_t));
        std::memcpy(rename->FileName, path.c_str(), rename->FileNameLength);
        moved = SetFileInformationByHandle(file, FileRenameInfoEx, rename, static_cast<DWORD>(info.size())) != 0;
    }
    CloseHandle(file);
    ok = ok && (moved || MoveFileExW(temp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH));
    if (!ok) {
        DeleteFileW(temp.c_str());
    }
    return ok;
}

// Sets one value (a text keeps its ending zero within `kept`), keeping the others.
void SetPsf(Psf& psf, const char* key, u16 format, u32 kept, std::string bytes) {
    if (format == kPsfText) {
        bytes = bytes.substr(0, kept - 1);
        bytes.push_back('\0');
    }
    for (auto& [name, value] : psf) {
        if (name == key) {
            value = PsfValue{format, kept, std::move(bytes)};
            return;
        }
    }
    psf.emplace_back(key, PsfValue{format, kept, std::move(bytes)});
}

std::string PsfText(const Psf& psf, const char* key) {
    for (const auto& [name, value] : psf) {
        if (name == key) {
            return std::string(value.bytes.c_str());
        }
    }
    return {};
}

u32 PsfNumber(const Psf& psf, const char* key) {
    for (const auto& [name, value] : psf) {
        if (name == key && value.bytes.size() >= 4) {
            u32 number = 0;
            std::memcpy(&number, value.bytes.data(), 4);
            return number;
        }
    }
    return 0;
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
             param, TitleIdText(), Config::Get().user_dir.empty() ? " (no user_dir configured!)" : "");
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
        cond->title_id ? FieldToString(cond->title_id->data, kTitleIdSize) : std::string(TitleIdText());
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
            // The texts the game stored with sceSaveDataSetParam (or the legacy build, or the PS4).
            const Psf psf = ReadPsf(ParamPath(TitleRoot(title) + L"\\" + std::wstring(saves[i].name.begin(),
                                                                                         saves[i].name.end())));
            const auto copy = [](char* to, size_t room, const std::string& text) {
                std::memcpy(to, text.data(), std::min(text.size(), room - 1));
            };
            copy(result->params[i].title, sizeof(Param::title), PsfText(psf, "MAINTITLE"));
            copy(result->params[i].sub_title, sizeof(Param::sub_title), PsfText(psf, "SUBTITLE"));
            copy(result->params[i].detail, sizeof(Param::detail), PsfText(psf, "DETAIL"));
            result->params[i].user_param = PsfNumber(psf, "SAVEDATA_LIST_PARAM");
        }
        if (result->infos) {
            std::memset(&result->infos[i], 0, sizeof(SearchInfo));
        }
    }
    if (written && result->infos) {
        SYSLIB_WARN_ONCE(kChannel, "sceSaveDataDirNameSearch: save sizes requested; they are left at zero "
                                   "(the texts come from each save's param.sfo)");
    }
    result->hit_num = hits;
    result->set_num = written;
    SYSLIB_CALL(kChannel, "sceSaveDataDirNameSearch(title \"%s\"%s, pattern=\"%s\", key=%u, order=%u, room=%u) -> %u found",
                title.c_str(), cond->title_id == nullptr ? " (none given: the running copy's)" : "",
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

    const std::wstring root = TitleRoot(TitleIdText());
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
    if (exists && !read_only) {
        BackUp(host_dir, name); // the game is about to write it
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
    const std::wstring root = TitleRoot(TitleIdText());
    const std::wstring host_dir = root.empty() ? std::wstring() : root + L"\\" + Widen(name);
    if (host_dir.empty() || !DirectoryExists(host_dir)) {
        LOG_INFO(kChannel, "sceSaveDataDelete(\"%s\"): no such save, nothing to do", name.c_str());
        return 0;
    }
    BackUp(host_dir, name, true);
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
    // Into the save's param.sfo, keeping what else is there (account, blocks, title id).
    const std::wstring path = ParamPath(slot->host_dir);
    Psf psf = ReadPsf(path);
    const auto text = [&](const char* from, size_t room) { return std::string(from, strnlen(from, room)); };
    const char* bytes = static_cast<const char*>(buffer);
    if (param_type == kParamAll && buffer_size >= sizeof(Param)) {
        const Param* p = static_cast<const Param*>(buffer);
        SetPsf(psf, "MAINTITLE", kPsfText, 128, text(p->title, sizeof(p->title)));
        SetPsf(psf, "SUBTITLE", kPsfText, 128, text(p->sub_title, sizeof(p->sub_title)));
        SetPsf(psf, "DETAIL", kPsfText, 1024, text(p->detail, sizeof(p->detail)));
        SetPsf(psf, "SAVEDATA_LIST_PARAM", kPsfNumber, 4, std::string(reinterpret_cast<const char*>(&p->user_param), 4));
    } else if (param_type == kParamTitle || param_type == kParamSubTitle || param_type == kParamDetail) {
        const u32 room = param_type == kParamDetail ? 1024 : 128;
        SetPsf(psf, param_type == kParamTitle ? "MAINTITLE" : param_type == kParamSubTitle ? "SUBTITLE" : "DETAIL",
               kPsfText, room, text(bytes, std::min<size_t>(buffer_size, room)));
    } else if (param_type == kParamUserParam && buffer_size >= 4) {
        SetPsf(psf, "SAVEDATA_LIST_PARAM", kPsfNumber, 4, std::string(bytes, 4));
    } else {
        LOG_WARN(kChannel, "sceSaveDataSetParam(\"%s\", type=%u, size=%llu): too small, not stored",
                 slot->dir_name.c_str(), param_type, static_cast<unsigned long long>(buffer_size));
        return kErrParameter;
    }
    if (PsfText(psf, "SAVEDATA_DIRECTORY").empty()) {
        SetPsf(psf, "SAVEDATA_DIRECTORY", kPsfText, 32, slot->dir_name);
    }
    if (!WritePsf(path, psf)) {
        LOG_WARN(kChannel, "sceSaveDataSetParam(\"%s\"): the save's param.sfo could not be written",
                 slot->dir_name.c_str());
        return kErrInternal;
    }
    SYSLIB_CALL(kChannel, "sceSaveDataSetParam(\"%s\", type=%u): stored (\"%s\")", slot->dir_name.c_str(), param_type,
                PsfText(psf, "SUBTITLE").c_str());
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

namespace Libs::SaveData {

Shown Describe(const std::string& dir_name) {
    Shown shown;
    if (dir_name.empty() || dir_name.size() >= kDirNameSize || !IsSafeName(dir_name, false)) {
        return shown;
    }
    const std::wstring root = TitleRoot(TitleIdText());
    const std::wstring dir = root + L"\\" + Widen(dir_name);
    if (root.empty() || !DirectoryExists(dir)) {
        return shown;
    }
    shown.exists = true;
    const Psf psf = ReadPsf(ParamPath(dir));
    shown.title = PsfText(psf, "MAINTITLE");
    shown.sub_title = PsfText(psf, "SUBTITLE");
    shown.detail = PsfText(psf, "DETAIL");
    shown.user_param = PsfNumber(psf, "SAVEDATA_LIST_PARAM");
    shown.mtime = FileTimeToUnix(NewestWrite(dir));
    return shown;
}

} // namespace Libs::SaveData
