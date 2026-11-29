// SPDX-License-Identifier: GPL-3.0-or-later
//
// Tests of src/libs/savedata.cpp without the game: the reader of a save's sce_sys\param.sfo (a good
// file is read; damaged ones, with an offset that wraps past 4 GB or an absurd size, neither crash
// the program nor yield a value) and the port's own copies of a save before the game changes it (a
// copy that fails leaves nothing half-made; a delete always copies first), and the write of
// param.sfo while the save dialog reads it (it succeeds, through a temporary file). Works in
// out\savedata-test\user, never in local\user.
//
//   powershell -NoProfile -File tools\check.ps1 -Exe out\savedata-test\t.exe src\tests\savedata_test.cpp
//       src\libs\savedata.cpp
//   out\savedata-test\t.exe

#include <windows.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

#include "base/log.h"
#include "core/runtime.h"
#include "hle/hle.h"
#include "kernel/vfs.h"
#include "libs/savedata.h"

// ---- stand-ins for the packages savedata.cpp calls ----

namespace Log {
bool Enabled(Level) { return false; }
void Write(Level, const char*, const char*, ...) {}
} // namespace Log

namespace Hle {
std::vector<Export>& Exports() {
    static std::vector<Export> exports;
    return exports;
}
void Register(const Export& e) { Exports().push_back(e); }
} // namespace Hle

namespace Runtime {
const std::string& TitleId() {
    static const std::string id = "CUSA00004"; // the EU copy, as the paths below expect
    return id;
}
} // namespace Runtime

namespace Vfs {
bool Mount(std::string_view, const std::vector<std::wstring>&, bool, Layout) { return true; }
bool Unmount(std::string_view) { return true; }
} // namespace Vfs

namespace {
std::wstring g_user_dir;
}

namespace Config {
const Settings& Get() {
    static Settings settings = [] {
        Settings s;
        s.user_dir = g_user_dir;
        return s;
    }();
    return settings;
}
} // namespace Config

// ---- the test ----

namespace {

int g_failures = 0;

void Expect(bool ok, const char* what) {
    std::printf("%s  %s\n", ok ? "ok  " : "FAIL", what);
    g_failures += ok ? 0 : 1;
}

struct Entry {
    std::string key;
    std::string value; // stored as text (format 0x0204)
    u32 kept;
    u32 value_offset; // within the value area
};

// A param.sfo with the given entries; `values_at` overrides where the value area starts.
std::string MakePsf(const std::vector<Entry>& entries, u32 values_at_override = 0) {
    std::string keys, values, table;
    for (const Entry& e : entries) {
        const u32 head[4] = {static_cast<u32>(keys.size()) | (0x0204u << 16), static_cast<u32>(e.value.size()),
                             e.kept, e.value_offset};
        table.append(reinterpret_cast<const char*>(head), sizeof(head));
        keys.append(e.key).push_back('\0');
        if (values.size() < e.value_offset + e.value.size()) {
            values.resize(e.value_offset + e.value.size(), '\0');
        }
        values.replace(e.value_offset, e.value.size(), e.value);
    }
    while (keys.size() % 4 != 0) {
        keys.push_back('\0');
    }
    const u32 keys_at = static_cast<u32>(20 + table.size());
    const u32 values_at = values_at_override ? values_at_override : static_cast<u32>(keys_at + keys.size());
    const u32 head[5] = {0x46535000u, 0x0101u, keys_at, values_at, static_cast<u32>(entries.size())};
    std::string file(reinterpret_cast<const char*>(head), sizeof(head));
    file += table + keys + values;
    file.resize(0x400, '\0'); // room, so a wrapped offset + size lands inside the file
    return file;
}

void MakeSave(const std::string& name, const std::string& psf) {
    const std::wstring dir = g_user_dir + L"\\savedata\\CUSA00004\\" + std::wstring(name.begin(), name.end()) +
                             L"\\sce_sys";
    for (size_t at = 0; at != std::wstring::npos;) {
        at = dir.find(L'\\', at + 1);
        CreateDirectoryW(dir.substr(0, at).c_str(), nullptr);
    }
    const HANDLE file = CreateFileW((dir + L"\\param.sfo").c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                                    FILE_ATTRIBUTE_NORMAL, nullptr);
    DWORD done = 0;
    WriteFile(file, psf.data(), static_cast<DWORD>(psf.size()), &done, nullptr);
    CloseHandle(file);
}

// A function of the library, called the way the game calls it.
template <typename Fn>
Fn Function(const char* name) {
    for (const Hle::Export& e : Hle::Exports()) {
        if (std::string(e.name) == name) {
            return reinterpret_cast<Fn>(e.address);
        }
    }
    std::printf("FAIL  %s is not registered\n", name);
    std::exit(1);
}

// Layouts of the PS4's structures (as in savedata.cpp).
struct DirName {
    char data[32];
};
struct Mount2 {
    s32 user_id;
    u32 padding;
    const DirName* dir_name;
    u64 blocks;
    u32 mount_mode;
    u8 reserved[36];
};
struct MountResult {
    char mount_point[16];
    u8 rest[48];
};
struct Delete {
    s32 user_id;
    u32 padding;
    const void* title_id;
    const DirName* dir_name;
    u8 rest[40];
};
static_assert(sizeof(Mount2) == 0x40 && sizeof(MountResult) == 0x40 && sizeof(Delete) == 0x40);
constexpr s32 kUser = 0x10000000;
constexpr u32 kReadWrite = 1 << 1;

using MountFn = PS4_ABI s32 (*)(const Mount2*, MountResult*);
using UmountFn = PS4_ABI s32 (*)(const void*);
using DeleteFn = PS4_ABI s32 (*)(const Delete*);

std::wstring SaveDir(const char* name) {
    return g_user_dir + L"\\savedata\\CUSA00004\\" + std::wstring(name, name + std::strlen(name));
}

void WriteFileText(const std::wstring& path, const char* text) {
    const HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL,
                                    nullptr);
    DWORD done = 0;
    WriteFile(file, text, static_cast<DWORD>(std::strlen(text)), &done, nullptr);
    CloseHandle(file);
}

// The copies of a save: for each, whether it holds `file`.
std::vector<bool> Copies(const char* name, const wchar_t* file) {
    const std::wstring root = g_user_dir + L"\\savedata-backup\\CUSA00004\\" +
                              std::wstring(name, name + std::strlen(name));
    std::vector<bool> copies;
    WIN32_FIND_DATAW fd;
    const HANDLE find = FindFirstFileW((root + L"\\*").c_str(), &fd);
    if (find == INVALID_HANDLE_VALUE) {
        return copies;
    }
    do {
        if (fd.cFileName[0] != L'.') {
            copies.push_back(GetFileAttributesW((root + L"\\" + fd.cFileName + L"\\" + file).c_str()) !=
                             INVALID_FILE_ATTRIBUTES);
        }
    } while (FindNextFileW(find, &fd));
    FindClose(find);
    return copies;
}

void TestCopies() {
    Function<PS4_ABI s32 (*)(const void*)>("sceSaveDataInitialize3")(nullptr);
    const auto mount = Function<MountFn>("sceSaveDataMount2");
    const auto umount = Function<UmountFn>("sceSaveDataUmount");
    const auto erase = Function<DeleteFn>("sceSaveDataDelete");

    // A file the copy cannot read (held open without sharing): the copy fails halfway.
    MakeSave("locked", MakePsf({{"MAINTITLE", "Locked", 128, 0}}));
    WriteFileText(SaveDir("locked") + L"\\a.bin", "a");
    WriteFileText(SaveDir("locked") + L"\\b.bin", "b");
    const HANDLE held = CreateFileW((SaveDir("locked") + L"\\b.bin").c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING,
                                    FILE_ATTRIBUTE_NORMAL, nullptr);
    DirName locked{"locked"};
    Mount2 m{kUser, 0, &locked, 0, kReadWrite, {}};
    MountResult r{};
    Expect(mount(&m, &r) == 0, "a save is mounted for writing");
    Expect(Copies("locked", L"a.bin").empty(), "a copy that failed halfway leaves nothing behind");
    umount(r.mount_point);
    CloseHandle(held);

    // Mounted for writing (copied), changed, then deleted at once: the delete copies again.
    MakeSave("recent", MakePsf({{"MAINTITLE", "Recent", 128, 0}}));
    DirName recent{"recent"};
    Mount2 m2{kUser, 0, &recent, 0, kReadWrite, {}};
    Expect(mount(&m2, &r) == 0 && Copies("recent", L"late.bin").size() == 1, "mounting for writing makes a copy");
    WriteFileText(SaveDir("recent") + L"\\late.bin", "written after the copy");
    umount(r.mount_point);
    Delete d{kUser, 0, nullptr, &recent, {}};
    Expect(erase(&d) == 0 && GetFileAttributesW(SaveDir("recent").c_str()) == INVALID_FILE_ATTRIBUTES,
           "the save is deleted");
    const std::vector<bool> copies = Copies("recent", L"late.bin");
    Expect(copies.size() == 2 && copies.back(), "a delete right after a copy copies again, with the latest writes");
}

// The search of saves by name (sceSaveDataDirNameSearch): '%' any text, '_' any one character,
// letters in either case.
struct SearchCond {
    s32 user_id;
    u32 padding;
    const void* title_id;
    const DirName* dir_name;
    u32 key, order;
    u8 reserved[32];
};
struct SearchResult {
    u32 hit_num, padding;
    DirName* dir_names;
    u32 dir_names_num, set_num;
    void* params;
    void* infos;
    u8 reserved[16];
};
static_assert(sizeof(SearchCond) == 0x40 && sizeof(SearchResult) == 0x38);

void TestSearch() {
    const auto search = Function<PS4_ABI s32 (*)(const SearchCond*, SearchResult*)>("sceSaveDataDirNameSearch");
    for (const char* name : {"SaveA1", "SaveB12", "other"}) {
        MakeSave(name, MakePsf({{"MAINTITLE", name, 128, 0}}));
    }
    const auto hits = [&](const char* pattern) {
        DirName wanted{};
        std::snprintf(wanted.data, sizeof(wanted.data), "%s", pattern);
        DirName names[16]{};
        SearchCond cond{kUser, 0, nullptr, &wanted, 0, 0, {}};
        SearchResult result{0, 0, names, 16, 0, nullptr, nullptr, {}};
        std::string found;
        if (search(&cond, &result) != 0) {
            return std::string("error");
        }
        for (u32 i = 0; i < result.set_num; ++i) {
            found += std::string(found.empty() ? "" : " ") + names[i].data;
        }
        return found;
    };
    Expect(hits("save%") == "SaveA1 SaveB12", "'%' matches any text, letters in either case");
    Expect(hits("SAVE__") == "SaveA1", "'_' matches exactly one character");
    Expect(hits("%12") == "SaveB12", "'%' at the start");
    Expect(hits("s%a_") == "SaveA1", "'%' and '_' together");
    Expect(hits("nothing%").empty(), "no save matches");
}

// The save's param.sfo is written while the save dialog reads it (as ReadPsf opens it): the write
// succeeds, the new text is there, and no temporary file is left.
void TestParamWhileRead() {
    const auto mount = Function<MountFn>("sceSaveDataMount2");
    const auto umount = Function<UmountFn>("sceSaveDataUmount");
    const auto set_param = Function<PS4_ABI s32 (*)(const void*, u32, const void*, u64)>("sceSaveDataSetParam");

    MakeSave("named", MakePsf({{"MAINTITLE", "Old title", 128, 0}}));
    DirName named{"named"};
    Mount2 m{kUser, 0, &named, 0, kReadWrite, {}};
    MountResult r{};
    Expect(mount(&m, &r) == 0, "a save is mounted for writing");
    const std::wstring param = SaveDir("named") + L"\\sce_sys\\param.sfo";
    const HANDLE reader = CreateFileW(param.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr,
                                      OPEN_EXISTING, 0, nullptr);
    const char title[] = "New title";
    Expect(set_param(r.mount_point, 1, title, sizeof(title)) == 0, "param.sfo is written while it is being read");
    CloseHandle(reader);
    umount(r.mount_point);
    Expect(Libs::SaveData::Describe("named").title == "New title", "the new title is in param.sfo");
    Expect(GetFileAttributesW((param + L".tmp").c_str()) == INVALID_FILE_ATTRIBUTES, "no temporary file is left");
}

} // namespace

int main() {
    wchar_t exe[MAX_PATH];
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    std::wstring folder = exe;
    folder.resize(folder.find_last_of(L'\\'));
    g_user_dir = folder + L"\\user";
    std::error_code ignored;
    std::filesystem::remove_all(g_user_dir, ignored); // a fresh start: copies of earlier runs would count

    MakeSave("good", MakePsf({{"MAINTITLE", "Good save", 128, 0}}));
    // The value area starts near 4 GB: its start plus the value's size wraps to a small number.
    MakeSave("wrapped", MakePsf({{"MAINTITLE", std::string(0x200, 'x'), 0x200, 0}}, 0xFFFFFF00u));
    // A size far beyond the file: writing the file back would reserve 4 GB.
    MakeSave("absurd", MakePsf({{"MAINTITLE", "Absurd", 0xFFFFFFFFu, 0}}));

    const Libs::SaveData::Shown good = Libs::SaveData::Describe("good");
    Expect(good.exists && good.title == "Good save", "a good param.sfo is read");
    const Libs::SaveData::Shown wrapped = Libs::SaveData::Describe("wrapped");
    Expect(wrapped.exists && wrapped.title.empty(), "an offset that wraps past 4 GB is ignored, no crash");
    const Libs::SaveData::Shown absurd = Libs::SaveData::Describe("absurd");
    Expect(absurd.exists && absurd.title.empty(), "a value with an absurd size is ignored");

    TestCopies();
    TestParamWhileRead();
    TestSearch();

    std::printf("%d failure(s)\n", g_failures);
    return g_failures == 0 ? 0 : 1;
}
