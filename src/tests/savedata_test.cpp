// SPDX-License-Identifier: GPL-3.0-or-later
//
// Test of the reader of a save's sce_sys\param.sfo (src/libs/savedata.cpp) without the game: a
// good file is read, and damaged ones (an offset that wraps past 4 GB, an absurd size) neither
// crash the program nor yield a value. Works in out\savedata-test\user, never in local\user.
//
//   powershell -NoProfile -File tools\check.ps1 -Exe out\savedata-test\t.exe src\tests\savedata_test.cpp
//       src\libs\savedata.cpp
//   out\savedata-test\t.exe

#include <windows.h>

#include <cstdio>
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
void Register(const Export&) {}
} // namespace Hle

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

} // namespace

int main() {
    wchar_t exe[MAX_PATH];
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    std::wstring folder = exe;
    folder.resize(folder.find_last_of(L'\\'));
    g_user_dir = folder + L"\\user";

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

    std::printf("%d failure(s)\n", g_failures);
    return g_failures == 0 ? 0 : 1;
}
