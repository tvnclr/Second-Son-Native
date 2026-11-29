// SPDX-License-Identifier: GPL-3.0-or-later
//
// Test of the path layer (src/kernel/vfs.cpp) without the game: a PS4 path never leads outside
// the folder it is mapped to, names Windows would read as something else are refused, writable
// locations land in the user folder and the game folder is read-only. Works in out\vfs-test.
//
//   powershell -NoProfile -File tools\check.ps1 -Exe out\vfs-test\t.exe src\tests\vfs_test.cpp
//       src\kernel\vfs.cpp
//   out\vfs-test\t.exe

#include <windows.h>

#include <cstdio>
#include <filesystem>
#include <string>

#include "base/log.h"
#include "core/runtime.h"
#include "kernel/errors.h"
#include "kernel/vfs.h"

// ---- stand-ins for the packages vfs.cpp calls ----

namespace Log {
bool Enabled(Level) { return false; }
void Write(Level, const char*, const char*, ...) {}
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

namespace {
std::wstring g_root;
}

namespace Config {
const Settings& Get() {
    static Settings settings = [] {
        Settings s;
        s.user_dir = g_root + L"\\user";
        s.game_base_dir = g_root + L"\\game";
        s.game_voice_language = 1; // the voices in English (the test's game folder has some of them)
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

bool EndsWith(const std::wstring& text, const std::wstring& tail) {
    return text.size() >= tail.size() && text.compare(text.size() - tail.size(), tail.size(), tail) == 0;
}

// Missing, owned by no location and with nowhere to be created.
bool Nowhere(const char* path) {
    Vfs::Node node;
    return Vfs::Lookup(path, &node) == Kernel::kENOENT && node.host.empty();
}

} // namespace

int main() {
    wchar_t exe[MAX_PATH];
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    g_root = exe;
    g_root.resize(g_root.find_last_of(L'\\'));
    std::error_code ignored;
    std::filesystem::remove_all(g_root + L"\\user", ignored);
    std::filesystem::create_directories(g_root + L"\\game", ignored);
    // The voice files: Brazilian has all four of these; English has the base file of the "audio"
    // pair but not its update's, and the whole "a" pair.
    std::filesystem::create_directories(g_root + L"\\game\\art\\cache\\psarc", ignored);
    for (const wchar_t* name : {L"eboot.bin", L"art\\cache\\lang_brazilian_audio.xpps",
                                L"art\\cache\\lang_brazilian_audio_p.xpps", L"art\\cache\\lang_english_audio.xpps",
                                L"art\\cache\\psarc\\brazilian_a.psarc", L"art\\cache\\psarc\\brazilian_a_p.psarc",
                                L"art\\cache\\psarc\\english_a.psarc", L"art\\cache\\psarc\\english_a_p.psarc"}) {
        if (FILE* f = _wfopen((g_root + L"\\game\\" + name).c_str(), L"wb")) {
            std::fclose(f);
        }
    }

    std::string normal;
    Expect(Vfs::Normalize("/data/../../Windows/x", &normal) == 0 && normal == "/Windows/x",
           "\"..\" cannot climb above the top");
    Expect(Nowhere("/data/../../Windows/x"), "a path that climbs out of /data reaches no location");
    Expect(Nowhere("/data/.."), "the top itself belongs to no location");
    Expect(Nowhere("/data/a:b"), "a drive or stream marker in a name is refused");
    Expect(Nowhere("/data/a\\..\\..\\x"), "a Windows separator in a name is refused");
    Expect(Nowhere("/data/x.") && Nowhere("/data/x "), "names ending in a dot or a space are refused");
    Expect(Nowhere("/data/a*b"), "wildcards in a name are refused");

    Vfs::Node node;
    Expect(Vfs::Lookup("/data/sub/new.bin", &node) == Kernel::kENOENT && !node.read_only &&
               node.host.starts_with(L"\\\\?\\") && EndsWith(node.host, L"\\user\\data\\sub\\new.bin"),
           "a new file in /data would be created inside the user folder");
    Expect(Vfs::Lookup("/temp/x", &node) == Kernel::kENOENT && EndsWith(node.host, L"\\user\\temp0\\x"),
           "/temp is the user folder's temp0");
    Expect(Vfs::Lookup("/app0/eboot.bin", &node) == 0 && node.kind == Vfs::Kind::File && node.read_only,
           "a game file is found and read-only");
    Expect(Vfs::Lookup("/app0/new.bin", &node) == Kernel::kENOENT && node.read_only,
           "nothing can be created in the game folder");
    Expect(Vfs::Lookup("relative.bin", &node) == Kernel::kENOENT && node.guest == "/app0/relative.bin" &&
               node.read_only,
           "a relative path is taken inside the read-only game folder");

    // The voice language (game_voice_language=1, English): a pair changes language only whole.
    Expect(Vfs::Lookup("/app0/art/cache/psarc/brazilian_a.psarc", &node) == 0 &&
               EndsWith(node.host, L"\\psarc\\english_a.psarc") &&
               node.guest == "/app0/art/cache/psarc/brazilian_a.psarc",
           "a voice file of a pair English has whole is read in English, under the name asked for");
    Expect(Vfs::Lookup("/app0/art/cache/psarc/brazilian_a_p.psarc", &node) == 0 &&
               EndsWith(node.host, L"\\psarc\\english_a_p.psarc"),
           "its update's file too");
    Expect(Vfs::Lookup("/app0/art/cache/lang_brazilian_audio.xpps", &node) == 0 &&
               EndsWith(node.host, L"\\lang_brazilian_audio.xpps"),
           "a base file whose update's file English lacks stays in Brazilian");
    Expect(Vfs::Lookup("/app0/art/cache/lang_brazilian_audio_p.xpps", &node) == 0 &&
               EndsWith(node.host, L"\\lang_brazilian_audio_p.xpps"),
           "and so does its update's file: never two languages in one pair");
    Expect(Vfs::Lookup("/app0/art/cache/psarc/english_a.psarc", &node) == 0 &&
               EndsWith(node.host, L"\\psarc\\english_a.psarc"),
           "a file already in the voice language is read as it is");

    std::printf("%d failure(s)\n", g_failures);
    return g_failures == 0 ? 0 : 1;
}
