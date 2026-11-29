// SPDX-License-Identifier: GPL-3.0-or-later
//
// Test of the directory listing the game reads (sceKernelGetdirentries, src/kernel/fs.cpp) without
// the game: every name comes out once, with "." and ".." first; in a writable location the records
// fill whole 512-byte blocks and never cross one; in the game folder the records follow each other
// and a read hands out whole records only. Works in out\fs-test.
//
//   powershell -NoProfile -File tools\check.ps1 -Exe out\fs-test\t.exe src\tests\fs_test.cpp
//       src\kernel\fs.cpp src\kernel\vfs.cpp src\core\addrspace.cpp src\tests\memory_test_support.cpp
//   out\fs-test\t.exe

#include <windows.h>

#include <cstdio>
#include <cstring>
#include <filesystem>
#include <map>
#include <string>
#include <vector>

#include "base/log.h"
#include "core/runtime.h"
#include "kernel/vfs.h"
#include "memory_test_support.h"

// ---- stand-ins for the packages fs.cpp and vfs.cpp call ----

namespace {
std::wstring g_root;
}

namespace Config {
const Settings& Get() {
    static Settings settings = [] {
        Settings s;
        s.user_dir = g_root + L"\\user";
        s.game_base_dir = g_root + L"\\game";
        return s;
    }();
    return settings;
}
} // namespace Config

namespace Log {
u64 Microseconds() { return 0; }
} // namespace Log

namespace Runtime {
void AddShutdownReport(void (*)()) {}
} // namespace Runtime

namespace Host::Window {
void* Handle() { return nullptr; }
bool Focused() { return false; }
} // namespace Host::Window

namespace Host::Notice {
void Show(const wchar_t*, unsigned) {}
} // namespace Host::Notice

// ---- the test ----

namespace {

using OpenFn = PS4_ABI s32 (*)(const char*, s32, u32);
using CloseFn = PS4_ABI s32 (*)(s32);
using GetdirentriesFn = PS4_ABI s32 (*)(s32, char*, s32, s64*);

void Touch(const std::wstring& path) {
    if (FILE* f = _wfopen(path.c_str(), L"wb")) {
        std::fclose(f);
    }
}

struct Listing {
    std::map<std::string, int> names; // how many times each name came out
    std::vector<std::string> order;
    bool records_ok = true; // every record whole, inside its read (and its block)
    bool first_base_zero = false;
    bool ended = false;
};

// Reads a whole directory `read_size` bytes at a time. `block`: the size records must fill
// exactly (512 in a writable location), 0 when records only follow each other.
Listing ReadAll(const char* path, s32 read_size, u32 block) {
    const auto open = reinterpret_cast<OpenFn>(TestSupport::FindExport("libkernel", "sceKernelOpen"));
    const auto close = reinterpret_cast<CloseFn>(TestSupport::FindExport("libkernel", "sceKernelClose"));
    const auto read = reinterpret_cast<GetdirentriesFn>(TestSupport::FindExport("libkernel", "sceKernelGetdirentries"));
    Listing out;
    const s32 fd = open(path, Kernel::Fs::kORdOnly | Kernel::Fs::kODirectory, 0);
    CHECK(fd >= 0);
    if (fd < 0) {
        return out;
    }
    std::vector<char> buffer(read_size);
    for (int call = 0; call < 1000; ++call) {
        s64 base = -1;
        const s32 got = read(fd, buffer.data(), read_size, &base);
        if (call == 0) {
            out.first_base_zero = base == 0;
        }
        if (got <= 0) {
            out.ended = got == 0;
            break;
        }
        if (block != 0 && got % block != 0) {
            out.records_ok = false;
        }
        for (s32 at = 0; at < got;) {
            Kernel::Fs::Dirent record;
            std::memcpy(&record, buffer.data() + at, 8);
            const bool crosses = block != 0 && (at % block) + record.d_reclen > block;
            if (record.d_reclen < 8 + record.d_namlen + 1 || at + record.d_reclen > got || crosses) {
                out.records_ok = false;
                break;
            }
            const std::string name(buffer.data() + at + 8, record.d_namlen);
            ++out.names[name];
            out.order.push_back(name);
            at += record.d_reclen;
        }
    }
    close(fd);
    return out;
}

} // namespace

int main() {
    wchar_t exe[MAX_PATH];
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    g_root = exe;
    g_root.resize(g_root.find_last_of(L'\\'));
    g_root += L"\\fs";
    std::error_code ignored;
    std::filesystem::remove_all(g_root, ignored);
    std::filesystem::create_directories(g_root + L"\\user\\data\\many", ignored);
    std::filesystem::create_directories(g_root + L"\\game\\few", ignored);
    Touch(g_root + L"\\game\\eboot.bin");

    // 40 names of 26 characters: 36-byte records, 14 to a 512-byte block, so the listing takes
    // several blocks and each block's last record is stretched to its end.
    std::vector<std::string> many;
    for (int i = 0; i < 40; ++i) {
        char name[64];
        std::snprintf(name, sizeof(name), "file-with-a-long-name-%02d.b", i);
        many.push_back(name);
        Touch(g_root + L"\\user\\data\\many\\" + std::wstring(name, name + std::strlen(name)));
    }
    std::filesystem::create_directories(g_root + L"\\user\\data\\many\\sub", ignored);
    many.push_back("sub");

    TestSupport::Section("A writable location: whole 512-byte blocks");
    for (const s32 size : {512, 1024, 600}) {
        const Listing list = ReadAll("/data/many", size, 512);
        CHECK(list.first_base_zero);
        CHECK(list.ended);
        CHECK(list.records_ok);
        CHECK_EQ(list.names.size(), many.size() + 2);
        CHECK(list.order.size() >= 2 && list.order[0] == "." && list.order[1] == "..");
        bool each_once = list.order.size() == many.size() + 2;
        for (const std::string& name : many) {
            each_once &= list.names.count(name) == 1 && list.names.at(name) == 1;
        }
        CHECK(each_once);
    }
    {
        const auto open = reinterpret_cast<OpenFn>(TestSupport::FindExport("libkernel", "sceKernelOpen"));
        const auto read = reinterpret_cast<GetdirentriesFn>(TestSupport::FindExport("libkernel", "sceKernelGetdirentries"));
        const s32 fd = open("/data/many", Kernel::Fs::kORdOnly | Kernel::Fs::kODirectory, 0);
        char small[100];
        CHECK(fd >= 0 && read(fd, small, sizeof(small), nullptr) < 0); // less than one block: refused
    }

    TestSupport::Section("The game folder: records one after the other, whole ones per read");
    std::vector<std::string> few = {"a", "second-file", "the-third-file-has-a-long-name"};
    for (const std::string& name : few) {
        Touch(g_root + L"\\game\\few\\" + std::wstring(name.begin(), name.end()));
    }
    for (const s32 size : {48, 64, 4096}) {
        const Listing list = ReadAll("/app0/few", size, 0);
        CHECK(list.first_base_zero);
        CHECK(list.ended);
        CHECK(list.records_ok);
        CHECK_EQ(list.order.size(), few.size() + 2);
        CHECK(list.order.size() >= 2 && list.order[0] == "." && list.order[1] == "..");
        for (const std::string& name : few) {
            CHECK_EQ(list.names.count(name), 1);
        }
    }
    {
        const auto open = reinterpret_cast<OpenFn>(TestSupport::FindExport("libkernel", "sceKernelOpen"));
        const auto read = reinterpret_cast<GetdirentriesFn>(TestSupport::FindExport("libkernel", "sceKernelGetdirentries"));
        const s32 fd = open("/app0/few", Kernel::Fs::kORdOnly | Kernel::Fs::kODirectory, 0);
        char small[16];
        CHECK(fd >= 0 && read(fd, small, sizeof(small), nullptr) < 0); // not even one record fits
    }
    return TestSupport::Finish();
}
