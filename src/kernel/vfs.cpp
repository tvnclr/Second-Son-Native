// SPDX-License-Identifier: GPL-3.0-or-later
// Path layer: PS4 path -> place on this machine. The interface and the table of locations are
// described in kernel/vfs.h.
#include "kernel/vfs.h"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <unordered_set>

#include <windows.h>

#include "base/log.h"
#include "core/runtime.h"
#include "host/notice.h"
#include "host/window.h"
#include "kernel/errors.h"

namespace Vfs {
namespace {

constexpr const char* kLog = "kernel.fs";

// Limits of the PS4's file system interface (FreeBSD's PATH_MAX and NAME_MAX).
constexpr size_t kMaxPathBytes = 1023;
constexpr size_t kMaxNameBytes = 255;

// One host folder of a location.
struct Layer {
    std::wstring root;           // "\\?\C:\Games\CUSA00004", no trailing backslash
    bool case_sensitive = false; // the folder tells "A" from "a" (unusual on Windows)
    bool patch = false;
};

struct MountPoint {
    std::string guest; // "/app0"
    std::vector<Layer> layers;
    bool read_only = false;
    Layout layout = Layout::Ufs;
    u32 id = 0;
};

struct State {
    std::shared_mutex mutex; // guards mounts
    std::vector<MountPoint> mounts;
    u32 next_id = 1;
    std::once_flag init_once;

    std::mutex warned_mutex;
    std::unordered_set<std::string> warned;
};

State& S() {
    static State state;
    return state;
}

// True the first time `key` is seen, so a message about it is logged once. The memory is bounded:
// after a few thousand distinct keys nothing new is remembered (and nothing more is reported).
bool FirstTime(const std::string& key) {
    State& s = S();
    std::scoped_lock lock{s.warned_mutex};
    if (s.warned.size() >= 4096) {
        return false;
    }
    return s.warned.insert(key).second;
}

bool Utf8ToWide(std::string_view in, std::wstring* out) {
    out->clear();
    if (in.empty()) {
        return true;
    }
    const int len = static_cast<int>(in.size());
    const int need = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, in.data(), len, nullptr, 0);
    if (need <= 0) {
        return false;
    }
    out->resize(static_cast<size_t>(need));
    return MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, in.data(), len, out->data(), need) ==
           need;
}

std::string WideToUtf8(std::wstring_view in) {
    std::string out;
    if (in.empty()) {
        return out;
    }
    const int len = static_cast<int>(in.size());
    const int need = WideCharToMultiByte(CP_UTF8, 0, in.data(), len, nullptr, 0, nullptr, nullptr);
    if (need <= 0) {
        return out;
    }
    out.resize(static_cast<size_t>(need));
    WideCharToMultiByte(CP_UTF8, 0, in.data(), len, out.data(), need, nullptr, nullptr);
    return out;
}

// A single PS4 file name that Windows can store unchanged. Everything that Windows would read as
// something other than a plain name is refused here: separators, drive and stream markers,
// wildcards. This check is what keeps a PS4 path inside the folder it is mapped to.
bool HostNameOk(std::wstring_view name) {
    if (name.empty() || name == L"." || name == L"..") {
        return false;
    }
    for (const wchar_t c : name) {
        if (c < 0x20) {
            return false;
        }
        switch (c) {
        case L'\\':
        case L'/':
        case L':':
        case L'*':
        case L'?':
        case L'"':
        case L'<':
        case L'>':
        case L'|':
            return false;
        default:
            break;
        }
    }
    // Windows tools cannot reach names that end in a dot or a space.
    return name.back() != L'.' && name.back() != L' ';
}

// The absolute form of a configured folder with the "\\?\" prefix. Paths in that form are taken
// literally by Windows: no length limit of 260, no special device names, no "." processing.
std::wstring ExtendedPath(const std::wstring& dir) {
    if (dir.empty()) {
        return {};
    }
    const DWORD need = GetFullPathNameW(dir.c_str(), 0, nullptr, nullptr);
    if (need == 0) {
        return {};
    }
    std::wstring full(need, L'\0');
    const DWORD got = GetFullPathNameW(dir.c_str(), need, full.data(), nullptr);
    if (got == 0 || got >= need) {
        return {};
    }
    full.resize(got);
    std::replace(full.begin(), full.end(), L'/', L'\\');
    while (full.size() > 1 && full.back() == L'\\') {
        full.pop_back(); // "C:\" becomes "C:"; Join puts the separator back
    }
    if (full.starts_with(L"\\\\?\\")) {
        return full;
    }
    if (full.starts_with(L"\\\\")) {
        return L"\\\\?\\UNC\\" + full.substr(2);
    }
    return L"\\\\?\\" + full;
}

std::wstring Join(const std::wstring& root, const std::wstring& rel) {
    if (rel.empty()) {
        return root.back() == L':' ? root + L'\\' : root;
    }
    return root + L'\\' + rel;
}

bool MakeDirs(const std::wstring& dir) {
    const DWORD attrs = GetFileAttributesW(dir.c_str());
    if (attrs != INVALID_FILE_ATTRIBUTES) {
        return (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0;
    }
    const size_t cut = dir.find_last_of(L'\\');
    if (cut != std::wstring::npos && cut > 6) { // 6: never climb above "\\?\C:"
        MakeDirs(dir.substr(0, cut));
    }
    return CreateDirectoryW(dir.c_str(), nullptr) != 0 || GetLastError() == ERROR_ALREADY_EXISTS;
}

u64 FileTimeValue(const FILETIME& ft) {
    return (static_cast<u64>(ft.dwHighDateTime) << 32) | ft.dwLowDateTime;
}

enum class Match : u8 { None, Exact, Folded };

struct Probe {
    Match match = Match::None;
    bool is_directory = false;
    u64 size = 0;
    u64 create_time = 0;
    u64 access_time = 0;
    u64 write_time = 0;
};

// Windows opened `rel` under some root and reports `actual` as the path it really has on disk.
// When the two differ only in letter case, the name the game asked for is not the name on disk.
Match CompareSpelling(std::wstring_view actual, std::wstring_view rel) {
    if (actual.size() < rel.size() + 1 || actual[actual.size() - rel.size() - 1] != L'\\') {
        return Match::Exact; // a link or a substituted folder is in the way: nothing to compare
    }
    const std::wstring_view tail = actual.substr(actual.size() - rel.size());
    if (tail == rel) {
        return Match::Exact;
    }
    if (CompareStringOrdinal(tail.data(), static_cast<int>(tail.size()), rel.data(),
                             static_cast<int>(rel.size()), TRUE) == CSTR_EQUAL) {
        return Match::Folded;
    }
    return Match::Exact; // differs for another reason (a link): nothing to compare
}

// Looks at one host path. `rel` is the part below the layer's root, used to tell an exact match
// from one that Windows made by ignoring letter case.
Probe ProbeHost(const std::wstring& host, const std::wstring& rel) {
    Probe p;
    const HANDLE h = CreateFileW(host.c_str(), FILE_READ_ATTRIBUTES,
                                 FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                                 OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        const DWORD e = GetLastError();
        if (e != ERROR_FILE_NOT_FOUND && e != ERROR_PATH_NOT_FOUND && e != ERROR_INVALID_NAME &&
            e != ERROR_DIRECTORY) {
            LOG_DEBUG(kLog, "cannot look at %s: Windows error %lu", WideToUtf8(host).c_str(), e);
        }
        return p;
    }
    BY_HANDLE_FILE_INFORMATION info{};
    if (!GetFileInformationByHandle(h, &info)) {
        LOG_DEBUG(kLog, "cannot query %s: Windows error %lu", WideToUtf8(host).c_str(),
                  GetLastError());
        CloseHandle(h);
        return p;
    }
    p.is_directory = (info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
    p.size = p.is_directory ? 0 : (static_cast<u64>(info.nFileSizeHigh) << 32) | info.nFileSizeLow;
    p.create_time = FileTimeValue(info.ftCreationTime);
    p.access_time = FileTimeValue(info.ftLastAccessTime);
    p.write_time = FileTimeValue(info.ftLastWriteTime);
    p.match = Match::Exact;

    if (!rel.empty()) {
        wchar_t fixed[600];
        std::wstring big;
        wchar_t* buf = fixed;
        DWORD cap = static_cast<DWORD>(std::size(fixed));
        DWORD n = GetFinalPathNameByHandleW(h, buf, cap, FILE_NAME_NORMALIZED | VOLUME_NAME_NONE);
        if (n >= cap) {
            big.resize(n + 1);
            buf = big.data();
            cap = static_cast<DWORD>(big.size());
            n = GetFinalPathNameByHandleW(h, buf, cap, FILE_NAME_NORMALIZED | VOLUME_NAME_NONE);
        }
        if (n > 0 && n < cap) {
            p.match = CompareSpelling(std::wstring_view(buf, n), rel);
        }
    }
    CloseHandle(h);
    return p;
}

// For a host folder that tells "A" from "a": finds `rel` name by name, taking in each directory
// the entry that equals the wanted name when letter case is ignored. Empty when there is none.
std::wstring FoldedSearch(const std::wstring& root, const std::wstring& rel) {
    std::wstring current = root;
    size_t pos = 0;
    while (pos < rel.size()) {
        size_t end = rel.find(L'\\', pos);
        if (end == std::wstring::npos) {
            end = rel.size();
        }
        const std::wstring_view name(rel.data() + pos, end - pos);
        WIN32_FIND_DATAW data{};
        const HANDLE find = FindFirstFileExW((current + L"\\*").c_str(), FindExInfoBasic, &data,
                                             FindExSearchNameMatch, nullptr, 0);
        if (find == INVALID_HANDLE_VALUE) {
            return {};
        }
        std::wstring chosen;
        do {
            const std::wstring_view entry(data.cFileName);
            if (entry == name) {
                chosen = entry; // an exact name always wins
                break;
            }
            if (chosen.empty() &&
                CompareStringOrdinal(entry.data(), static_cast<int>(entry.size()), name.data(),
                                     static_cast<int>(name.size()), TRUE) == CSTR_EQUAL) {
                chosen = entry;
            }
        } while (FindNextFileW(find, &data));
        FindClose(find);
        if (chosen.empty()) {
            return {};
        }
        current += L'\\';
        current += chosen;
        pos = end + 1;
    }
    return current;
}

// Windows folders normally ignore letter case, but a folder can be switched to case-sensitive.
// Probe: take an entry whose name has a letter and ask for it with the case inverted.
bool HostFolderIsCaseSensitive(const std::wstring& root) {
    WIN32_FIND_DATAW data{};
    const HANDLE find = FindFirstFileExW((root + L"\\*").c_str(), FindExInfoBasic, &data,
                                         FindExSearchNameMatch, nullptr, 0);
    if (find == INVALID_HANDLE_VALUE) {
        return false;
    }
    bool sensitive = false;
    do {
        std::wstring name = data.cFileName;
        if (name == L"." || name == L"..") {
            continue;
        }
        bool changed = false;
        for (wchar_t& c : name) {
            if (c >= L'a' && c <= L'z') {
                c = static_cast<wchar_t>(c - L'a' + L'A');
                changed = true;
            } else if (c >= L'A' && c <= L'Z') {
                c = static_cast<wchar_t>(c - L'A' + L'a');
                changed = true;
            }
        }
        if (changed) {
            sensitive = GetFileAttributesW((root + L'\\' + name).c_str()) == INVALID_FILE_ATTRIBUTES;
            break;
        }
    } while (FindNextFileW(find, &data));
    FindClose(find);
    return sensitive;
}

struct DeviceName {
    std::string_view path;
    Device device;
};
// Device files this program provides. Everything the game prints ends up in the log.
constexpr DeviceName kDevices[] = {
    {"/dev/null", Device::Null},
    {"/dev/stdin", Device::Stdin},
    {"/dev/deci_stdin", Device::Stdin},
    {"/dev/fd/0", Device::Stdin},
    {"/dev/stdout", Device::Stdout},
    {"/dev/deci_stdout", Device::Stdout},
    {"/dev/fd/1", Device::Stdout},
    {"/dev/console", Device::Stdout},
    {"/dev/deci_tty6", Device::Stdout},
    {"/dev/stderr", Device::Stderr},
    {"/dev/deci_stderr", Device::Stderr},
    {"/dev/fd/2", Device::Stderr},
    {"/dev/random", Device::Random},
    {"/dev/urandom", Device::Random},
    {"/dev/srandom", Device::Random},
};

bool IsUnder(std::string_view path, std::string_view dir) {
    return path.size() >= dir.size() && path.substr(0, dir.size()) == dir &&
           (path.size() == dir.size() || path[dir.size()] == '/');
}

// The location that owns a normalised path: the one with the longest matching PS4 folder.
// The caller holds the lock.
const MountPoint* FindMount(std::string_view guest) {
    const MountPoint* best = nullptr;
    for (const MountPoint& m : S().mounts) {
        if (IsUnder(guest, m.guest) && (!best || m.guest.size() > best->guest.size())) {
            best = &m;
        }
    }
    return best;
}

// Adds or replaces a location. Does not trigger Init (Init itself uses it).
bool AddMount(std::string_view guest_dir, const std::vector<std::wstring>& host_dirs,
              bool read_only, Layout layout, bool first_layer_is_patch = false) {
    std::string guest;
    if (guest_dir.empty() || guest_dir[0] != '/' || Normalize(guest_dir, &guest) != 0 ||
        guest == "/" || IsUnder(guest, "/dev")) {
        LOG_WARN(kLog, "cannot map '%.*s': not a usable PS4 folder",
                 static_cast<int>(guest_dir.size()), guest_dir.data());
        return false;
    }
    if (!read_only && host_dirs.size() != 1) {
        LOG_WARN(kLog, "cannot map %s: a writable location needs exactly one folder", guest.c_str());
        return false;
    }

    MountPoint mount;
    mount.guest = guest;
    mount.read_only = read_only;
    mount.layout = layout;
    for (const std::wstring& dir : host_dirs) {
        Layer layer;
        layer.root = ExtendedPath(dir);
        if (layer.root.empty()) {
            continue;
        }
        if (!read_only && !MakeDirs(layer.root)) {
            LOG_WARN(kLog, "cannot create folder %s for %s", WideToUtf8(layer.root).c_str(),
                     guest.c_str());
            continue;
        }
        const DWORD attrs = GetFileAttributesW(Join(layer.root, L"").c_str());
        if (attrs == INVALID_FILE_ATTRIBUTES || !(attrs & FILE_ATTRIBUTE_DIRECTORY)) {
            LOG_WARN(kLog, "folder %s for %s does not exist; ignored",
                     WideToUtf8(layer.root).c_str(), guest.c_str());
            continue;
        }
        layer.case_sensitive = HostFolderIsCaseSensitive(layer.root);
        layer.patch = first_layer_is_patch && &dir == &host_dirs.front();
        mount.layers.push_back(std::move(layer));
    }
    if (mount.layers.empty()) {
        LOG_WARN(kLog, "cannot map %s: no usable folder", guest.c_str());
        return false;
    }

    for (size_t i = 0; i < mount.layers.size(); ++i) {
        LOG_INFO(kLog, "%s%s -> %s%s%s", guest.c_str(), i == 0 ? "" : " (below)",
                 WideToUtf8(mount.layers[i].root).c_str(), read_only ? " [read-only]" : "",
                 mount.layers[i].case_sensitive ? " [case-sensitive folder]" : "");
    }

    State& s = S();
    std::unique_lock lock{s.mutex};
    mount.id = s.next_id++;
    for (MountPoint& existing : s.mounts) {
        if (existing.guest == guest) {
            existing = std::move(mount);
            return true;
        }
    }
    s.mounts.push_back(std::move(mount));
    return true;
}

void ChooseVoice(const Config::Settings& cfg); // below, "The voice language"
void CheckUpdate(const Config::Settings& cfg, bool notice); // below, "The update"

void InitOnce() {
    const Config::Settings& cfg = Config::Get();

    std::vector<std::wstring> game;
    if (!cfg.game_patch_dir.empty()) {
        game.push_back(cfg.game_patch_dir);
    }
    if (!cfg.game_base_dir.empty()) {
        game.push_back(cfg.game_base_dir);
    }
    if (game.empty()) {
        LOG_WARN(kLog, "no game folder is configured: /app0 does not exist");
    } else {
        AddMount("/app0", game, true, Layout::Pfs, !cfg.game_patch_dir.empty());
        // The development kit's view of the same folder. The game still names it.
        AddMount("/hostapp", game, true, Layout::Pfs);
        CheckUpdate(cfg, true);
        ChooseVoice(cfg);
    }

    if (cfg.user_dir.empty()) {
        LOG_WARN(kLog, "no user folder is configured: the game has nowhere to write");
    } else {
        AddMount("/data", {cfg.user_dir + L"\\data"}, false, Layout::Ufs);
        AddMount("/download0", {cfg.user_dir + L"\\download0"}, false, Layout::Ufs);
        AddMount("/temp0", {cfg.user_dir + L"\\temp0"}, false, Layout::Ufs);
        AddMount("/temp", {cfg.user_dir + L"\\temp0"}, false, Layout::Ufs);
    }
}

// Splits the part of a normalised path below its location into Windows names: "art\maps\a.bin".
// False when a name cannot be stored by Windows.
bool HostRelative(std::string_view guest, const MountPoint& mount, std::wstring* rel) {
    rel->clear();
    if (guest.size() <= mount.guest.size()) {
        return true; // the location's own folder
    }
    std::string_view rest = guest.substr(mount.guest.size() + 1);
    while (!rest.empty()) {
        const size_t slash = rest.find('/');
        const std::string_view name = rest.substr(0, slash);
        std::wstring wide;
        if (!Utf8ToWide(name, &wide) || !HostNameOk(wide)) {
            return false;
        }
        if (!rel->empty()) {
            rel->push_back(L'\\');
        }
        rel->append(wide);
        rest = slash == std::string_view::npos ? std::string_view{} : rest.substr(slash + 1);
    }
    return true;
}

void FillFromProbe(Node* out, const Probe& p, std::wstring host) {
    out->kind = p.is_directory ? Kind::Directory : Kind::File;
    out->case_folded = p.match == Match::Folded;
    out->host = std::move(host);
    out->size = p.size;
    out->create_time = p.create_time;
    out->access_time = p.access_time;
    out->write_time = p.write_time;
}

// Lookup for a normalised path in out->guest (the rest of `out` as Node{} left it).
s32 Resolve(Node* out, bool* from_patch) {
    const std::string& guest = out->guest;

    if (IsUnder(guest, "/dev")) {
        for (const DeviceName& d : kDevices) {
            if (guest == d.path) {
                out->kind = Kind::Device;
                out->device = d.device;
                return 0;
            }
        }
        if (FirstTime("dev:" + guest)) {
            LOG_WARN(kLog, "device %s is not provided: reported as missing", guest.c_str());
        }
        return Kernel::kENOENT;
    }

    State& s = S();
    std::shared_lock lock{s.mutex};
    const MountPoint* mount = FindMount(guest);
    if (!mount) {
        if (FirstTime("none:" + guest)) {
            LOG_WARN(kLog, "path %s is outside every known location: reported as missing",
                     guest.c_str());
        }
        return Kernel::kENOENT;
    }
    out->mount_id = mount->id;
    out->read_only = mount->read_only;
    out->layout = mount->layout;
    out->mount_root = guest.size() == mount->guest.size();

    std::wstring rel;
    if (!HostRelative(guest, *mount, &rel)) {
        if (FirstTime("name:" + guest)) {
            LOG_WARN(kLog, "path %s has a name Windows cannot store: reported as missing",
                     guest.c_str());
        }
        return Kernel::kENOENT; // host stays empty: it cannot be created either
    }

    // First pass: the exact name, layer by layer. A name that Windows matched by ignoring case is
    // only remembered, so an exact name in a lower layer still wins.
    Probe folded;
    std::wstring folded_host;
    const Layer* folded_layer = nullptr;
    for (const Layer& layer : mount->layers) {
        std::wstring host = Join(layer.root, rel);
        const Probe p = ProbeHost(host, rel);
        if (p.match == Match::Exact) {
            FillFromProbe(out, p, std::move(host));
            if (from_patch) {
                *from_patch = layer.patch;
            }
            return 0;
        }
        if (p.match == Match::Folded && !folded_layer) {
            folded = p;
            folded_host = std::move(host);
            folded_layer = &layer;
        }
    }
    // Second pass, only for host folders that are themselves case-sensitive: search by hand.
    if (!folded_layer && !rel.empty()) {
        for (const Layer& layer : mount->layers) {
            if (!layer.case_sensitive) {
                continue;
            }
            std::wstring host = FoldedSearch(layer.root, rel);
            if (host.empty()) {
                continue;
            }
            Probe p = ProbeHost(host, std::wstring{});
            if (p.match != Match::None) {
                p.match = Match::Folded;
                folded = p;
                folded_host = std::move(host);
                folded_layer = &layer;
                break;
            }
        }
    }
    if (folded_layer) {
        if (FirstTime("case:" + guest)) {
            LOG_WARN(kLog, "%s does not exist with this spelling; using %s (letter case differs)",
                     guest.c_str(), WideToUtf8(folded_host).c_str());
        }
        FillFromProbe(out, folded, std::move(folded_host));
        if (from_patch) {
            *from_patch = folded_layer->patch;
        }
        return 0;
    }

    out->host = Join(mount->layers.front().root, rel);
    return Kernel::kENOENT;
}

// ---- The voice language (Config game_voice_language) ----------------------------------------------
//
// The game turns the console's language number into a name with a table in its executable (the
// number is the place in the table; read from update 1.07's eboot.bin) and opens the texts as
// art/cache/lang_<name>_text.xpps and the voices as these files (a run with --log_level=debug on
// the US copy with game_language=17, 28/11/2026):
//   art/cache/lang_<name>_audio.xpps, lang_<name>_audio_p.xpps   voice lines held in memory, with
//         the lip-sync records of the scenes ("vis0"), and the update's additions to them
//   art/cache/psarc/<name>_a.psarc, <name>_b.psarc, <name>_a_p.psarc, <name>_b_p.psarc   the
//         dialogue read from disc while it plays (Wwise .wem files under /dialogue), and the
//         update's
// The cut-scene films (art/movies/*.bsf) are pictures only, the same in both copies; music_*.psarc
// has no language. With game_voice_language set, each voice file the game opens is taken in that
// language instead, when the copy has it, and the game keeps the name it asked for (so the sizes it
// reads and the files it opens agree). Each file goes with its update's file (`_audio` with
// `_audio_p`, `_a` with `_a_p`, `_b` with `_b_p`): a pair changes language only when the voice
// language has every file of the pair the game's own language has, so a base file and its update's
// never come from two languages (review of 28/11, item 5); a pair left in the game's language is
// logged once.
constexpr std::string_view kLanguageNames[] = {
    "japanese", "english",   "french",  "spanish",   "german",  "italian",  "dutch",  "portuguese",
    "russian",  "korean",    "chinese", "chinese_s", "finnish", "swedish",  "danish", "norwegian",
    "polish",   "brazilian", "british", "turkish",   "latino",  "arabic",   "quebecois",
};

struct VoiceFile {
    std::string_view before; // the PS4 path up to the language's name
    std::string_view after;  // and after it
};
constexpr std::string_view kVoiceFolder = "/app0/art/cache/";
constexpr VoiceFile kVoiceFiles[] = {
    {"/app0/art/cache/lang_", "_audio.xpps"},  {"/app0/art/cache/lang_", "_audio_p.xpps"},
    {"/app0/art/cache/psarc/", "_a.psarc"},    {"/app0/art/cache/psarc/", "_b.psarc"},
    {"/app0/art/cache/psarc/", "_a_p.psarc"},  {"/app0/art/cache/psarc/", "_b_p.psarc"},
};
// The other file of each one's pair (a base file and its update's), by place in kVoiceFiles.
constexpr size_t kVoicePartner[] = {1, 0, 4, 5, 2, 3};
static_assert(std::size(kVoicePartner) == std::size(kVoiceFiles));

// Whether the copy has voice file `kind` (a place in kVoiceFiles) in the language `name`.
bool HasVoiceFile(size_t kind, std::string_view name) {
    Node node;
    node.guest.append(kVoiceFiles[kind].before).append(name).append(kVoiceFiles[kind].after);
    return Resolve(&node, nullptr) == 0 && node.kind == Kind::File;
}

// The voice language's name, set once by ChooseVoice before any lookup; empty: no redirection.
std::string g_voice;

void ChooseVoice(const Config::Settings& cfg) {
    const u32 number = cfg.game_voice_language;
    if (number == 0) {
        return;
    }
    if (number >= std::size(kLanguageNames)) {
        LOG_WARN(kLog, "game_voice_language=%u: the game has no language of that number; the voices follow the text",
                 number);
        return;
    }
    const std::string_view name = kLanguageNames[number];
    Node pack;
    pack.guest.append(kVoiceFiles[0].before).append(name).append(kVoiceFiles[0].after);
    if (Resolve(&pack, nullptr) != 0 || pack.kind != Kind::File) {
        LOG_WARN(kLog,
                 "game_voice_language=%u (%.*s): this copy has no voices in that language (no %s); the voices follow "
                 "the text",
                 number, static_cast<int>(name.size()), name.data(), pack.guest.c_str());
        return;
    }
    g_voice = name;
    LOG_INFO(kLog, "game_voice_language=%u: the game's voice files are read in %s (the text: game_language=%u)",
             number, g_voice.c_str(), cfg.game_language);
}

// The same voice file in the voice language; empty when `guest` is no voice file, already one of
// that language, or of a pair the voice language does not have whole.
std::string VoiceCounterpart(std::string_view guest) {
    if (g_voice.empty() || !guest.starts_with(kVoiceFolder)) {
        return {};
    }
    for (size_t kind = 0; kind < std::size(kVoiceFiles); ++kind) {
        const VoiceFile& file = kVoiceFiles[kind];
        if (guest.size() <= file.before.size() + file.after.size() || !guest.starts_with(file.before) ||
            !guest.ends_with(file.after)) {
            continue;
        }
        const std::string_view name =
            guest.substr(file.before.size(), guest.size() - file.before.size() - file.after.size());
        if (name == g_voice || std::find(std::begin(kLanguageNames), std::end(kLanguageNames), name) ==
                                   std::end(kLanguageNames)) {
            return {};
        }
        for (const size_t member : {kind, kVoicePartner[kind]}) {
            if (HasVoiceFile(member, name) && !HasVoiceFile(member, g_voice)) {
                const size_t first = std::min(kind, kVoicePartner[kind]);
                if (FirstTime("voice-pair:" + std::string(name) + ":" + std::to_string(first))) {
                    LOG_WARN(kLog,
                             "voice: this copy has no %.*s%s%.*s, so %.*s%.*s%.*s and its update's file stay in %.*s",
                             static_cast<int>(kVoiceFiles[member].before.size()), kVoiceFiles[member].before.data(),
                             g_voice.c_str(), static_cast<int>(kVoiceFiles[member].after.size()),
                             kVoiceFiles[member].after.data(), static_cast<int>(kVoiceFiles[first].before.size()),
                             kVoiceFiles[first].before.data(), static_cast<int>(name.size()), name.data(),
                             static_cast<int>(kVoiceFiles[first].after.size()), kVoiceFiles[first].after.data(),
                             static_cast<int>(name.size()), name.data());
                }
                return {};
            }
        }
        std::string out;
        out.append(file.before).append(g_voice).append(file.after);
        return out;
    }
    return {};
}

// ---- The update ------------------------------------------------------------------------------------
//
// The port is made for update 1.07 of the game: the linker's changes to the game's code check its
// bytes, the shader caches and the prompt pictures' keys come from it. Without any update the game
// is its disc version, 1.00, whose program the port cannot load: on both the EU and the US disc it
// is linked at a fixed address (ELF type 0xFE00; loader/program_file.cpp), so the run ends at the
// load. An update of another version may run (the linker leaves out every change whose bytes
// differ, and says so). Either way it is said plainly: in the log when the game folders are mapped
// (or at the end, when the game never got that far) and, for a game that runs, over the game.

// One text field of a PSF file (sce_sys/param.sfo): a 20-byte header ("\0PSF", version, where the
// key and the data tables start, how many entries), then 16-byte entries (key offset, format,
// length, room, data offset). Empty when the file or the field is not there.
std::string ParamText(const std::wstring& path, const char* key) {
    const HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                 nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        return {};
    }
    std::string data(64 * 1024, '\0');
    DWORD got = 0;
    const bool read = ReadFile(h, data.data(), static_cast<DWORD>(data.size()), &got, nullptr) != 0;
    CloseHandle(h);
    data.resize(read ? got : 0);
    const auto u32_at = [&](size_t at) {
        u32 v = 0;
        if (at + 4 <= data.size()) {
            std::memcpy(&v, data.data() + at, 4);
        }
        return v;
    };
    if (data.size() < 20 || data.compare(0, 4, std::string_view("\0PSF", 4)) != 0) {
        return {};
    }
    const u32 keys = u32_at(8), values = u32_at(12), count = u32_at(16);
    for (u32 i = 0; i < count && 20 + 16 * (static_cast<size_t>(i) + 1) <= data.size(); ++i) {
        const size_t entry = 20 + 16 * static_cast<size_t>(i);
        const size_t key_at = keys + (u32_at(entry) & 0xFFFF), length = u32_at(entry + 4);
        const size_t value_at = static_cast<size_t>(values) + u32_at(entry + 12);
        if (key_at < data.size() && std::strcmp(data.c_str() + key_at, key) == 0 && value_at + length <= data.size()) {
            std::string value = data.substr(value_at, length);
            value.resize(std::strlen(value.c_str()));
            return value;
        }
    }
    return {};
}

// Shows the notice once the game's window is in front (a notice only shows over the game), up to
// five minutes after the start.
DWORD WINAPI UpdateNoticeMain(void* parameter) {
    const std::unique_ptr<std::wstring> text(static_cast<std::wstring*>(parameter));
    for (int i = 0; i < 600; ++i) {
        if (Host::Window::Handle() != nullptr && (Host::Window::Focused() || Config::Get().notice_at != 0)) {
            Sleep(2000); // past the window's first moments
            Host::Notice::Show(text->c_str(), 15000);
            return 0;
        }
        Sleep(500);
    }
    return 0;
}

std::atomic<bool> g_update_checked{false};

// `notice`: also over the game, once its window is in front.
void CheckUpdate(const Config::Settings& cfg, bool notice) {
    if (g_update_checked.exchange(true)) {
        return;
    }
    const std::string base =
        cfg.game_base_dir.empty() ? std::string{} : ParamText(cfg.game_base_dir + L"\\sce_sys\\param.sfo", "APP_VER");
    std::string version, why;
    if (cfg.game_patch_dir.empty()) {
        why = "no update folder is set (game_patch_dir)";
    } else {
        version = ParamText(cfg.game_patch_dir + L"\\sce_sys\\param.sfo", "APP_VER");
        const std::string folder = WideToUtf8(cfg.game_patch_dir);
        if (version == "01.07") {
            LOG_INFO(kLog, "update 01.07 of the game: %s (base version %s)", folder.c_str(),
                     base.empty() ? "unknown" : base.c_str());
            return;
        }
        why = version.empty() ? "the update folder " + folder + " has no readable sce_sys\\param.sfo"
                              : "the update folder " + folder + " holds version " + version;
    }
    std::wstring text = L"Update 1.07 of the game was not found: ";
    if (version.empty()) {
        LOG_ERROR(kLog,
                  "update 1.07 of the game was not found: %s. Without an update the game is its disc version (%s), "
                  "whose program the port cannot load (it is linked at a fixed address, on the EU and the US disc "
                  "alike): the port needs update 1.07",
                  why.c_str(), base.empty() ? "unknown" : base.c_str());
        text += L"the port cannot start the game without it.";
    } else {
        LOG_WARN(kLog,
                 "update 1.07 of the game was not found: %s. The port is made for 1.07: its changes to the game's code "
                 "are left out where the code differs (the linker says which) and some parts may not work",
                 why.c_str());
        text += L"the game runs as version " + std::wstring(version.begin(), version.end()) +
                L".\nThe port is made for 1.07, so some parts may not work.";
    }
    if (!notice || !cfg.window) {
        return;
    }
    auto* shown = new std::wstring(std::move(text));
    if (const HANDLE thread = CreateThread(nullptr, 0, &UpdateNoticeMain, shown, 0, nullptr); thread != nullptr) {
        CloseHandle(thread);
    } else {
        delete shown;
    }
}

// A run that ends before the game reached its files (a disc version the loader refuses ends at the
// load) still says what is missing, after the reason it ended. Not for a replay: it has no game.
void CheckUpdateAtEnd() {
    const Config::Settings& cfg = Config::Get();
    if (cfg.replay.empty() && (!cfg.game_base_dir.empty() || !cfg.game_patch_dir.empty())) {
        CheckUpdate(cfg, false);
    }
}
const int g_update_report = (Runtime::AddShutdownReport(&CheckUpdateAtEnd), 0);

} // namespace

void Init() {
    std::call_once(S().init_once, InitOnce);
}

bool Mount(std::string_view guest_dir, const std::vector<std::wstring>& host_dirs, bool read_only,
           Layout layout) {
    Init();
    return AddMount(guest_dir, host_dirs, read_only, layout);
}

bool Unmount(std::string_view guest_dir) {
    Init();
    std::string guest;
    if (Normalize(guest_dir, &guest) != 0) {
        return false;
    }
    State& s = S();
    std::unique_lock lock{s.mutex};
    const auto it = std::find_if(s.mounts.begin(), s.mounts.end(),
                                 [&](const MountPoint& m) { return m.guest == guest; });
    if (it == s.mounts.end()) {
        return false;
    }
    s.mounts.erase(it);
    LOG_INFO(kLog, "%s is no longer mapped", guest.c_str());
    return true;
}

std::wstring UserDir(std::wstring_view sub_folder) {
    const std::wstring& user = Config::Get().user_dir;
    if (user.empty()) {
        return {};
    }
    // The sub-folder comes from our own code, but it gets the same scrutiny as a game path:
    // plain names only, so the result stays inside the user folder.
    std::wstring rel;
    size_t pos = 0;
    while (pos <= sub_folder.size()) {
        size_t end = sub_folder.find_first_of(L"\\/", pos);
        if (end == std::wstring_view::npos) {
            end = sub_folder.size();
        }
        const std::wstring_view name = sub_folder.substr(pos, end - pos);
        if (!name.empty()) {
            if (!HostNameOk(name)) {
                LOG_WARN(kLog, "refused user folder '%s'", WideToUtf8(sub_folder).c_str());
                return {};
            }
            if (!rel.empty()) {
                rel.push_back(L'\\');
            }
            rel.append(name);
        }
        pos = end + 1;
    }
    const std::wstring root = ExtendedPath(user);
    if (root.empty()) {
        return {};
    }
    const std::wstring dir = Join(root, rel);
    if (!MakeDirs(dir)) {
        LOG_WARN(kLog, "cannot create user folder %s", WideToUtf8(dir).c_str());
        return {};
    }
    return dir;
}

s32 Normalize(std::string_view path, std::string* out) {
    out->clear();
    if (path.empty()) {
        return Kernel::kENOENT;
    }
    if (path.size() > kMaxPathBytes) {
        return Kernel::kENAMETOOLONG;
    }
    std::string relative_base;
    if (path[0] != '/') {
        // The working directory of a PS4 application is its own folder.
        if (FirstTime(std::string("rel:").append(path))) {
            LOG_WARN(kLog, "relative path '%.*s' taken as relative to /app0",
                     static_cast<int>(path.size()), path.data());
        }
        relative_base = "/app0/";
        relative_base.append(path);
        path = relative_base;
    }

    std::vector<std::string_view> names;
    size_t pos = 0;
    while (pos < path.size()) {
        size_t end = path.find('/', pos);
        if (end == std::string_view::npos) {
            end = path.size();
        }
        const std::string_view name = path.substr(pos, end - pos);
        pos = end + 1;
        if (name.empty() || name == ".") {
            continue;
        }
        if (name == "..") {
            if (!names.empty()) {
                names.pop_back(); // ".." at the top stays at the top, as on any Unix
            }
            continue;
        }
        if (name.size() > kMaxNameBytes) {
            return Kernel::kENAMETOOLONG;
        }
        names.push_back(name);
    }

    if (names.empty()) {
        *out = "/";
        return 0;
    }
    std::string result;
    result.reserve(path.size());
    for (const std::string_view name : names) {
        result.push_back('/');
        result.append(name);
    }
    *out = std::move(result);
    return 0;
}

s32 Lookup(std::string_view path, Node* out, bool* from_patch) {
    Init();
    *out = Node{};
    if (const s32 err = Normalize(path, &out->guest); err != 0) {
        return err;
    }
    // A voice file of another language than game_voice_language: that language's file, under the
    // name the game asked for.
    if (std::string voice = VoiceCounterpart(out->guest); !voice.empty()) {
        Node other;
        other.guest = std::move(voice);
        bool other_from_patch = false;
        if (Resolve(&other, &other_from_patch) == 0 && other.kind == Kind::File) {
            if (FirstTime("voice:" + out->guest)) {
                LOG_INFO(kLog, "voice: %s is read from %s (game_voice_language)", out->guest.c_str(),
                         other.guest.c_str());
            }
            other.guest = std::move(out->guest);
            *out = std::move(other);
            if (from_patch) {
                *from_patch = other_from_patch;
            }
            return 0;
        }
        const s32 found = Resolve(out, from_patch);
        if (found == 0 && FirstTime("voice-missing:" + out->guest)) {
            LOG_WARN(kLog, "voice: this copy has no %s: %s is read in the game's own language", other.guest.c_str(),
                     out->guest.c_str());
        }
        return found;
    }
    return Resolve(out, from_patch);
}

s32 List(std::string_view path, std::vector<DirEntry>* out) {
    out->clear();
    Node node;
    if (const s32 err = Lookup(path, &node); err != 0) {
        return err;
    }
    if (node.kind != Kind::Directory) {
        return Kernel::kENOTDIR;
    }

    // The directory may exist in several layers: collect the folder of each.
    std::vector<std::wstring> folders;
    {
        State& s = S();
        std::shared_lock lock{s.mutex};
        const MountPoint* mount = FindMount(node.guest);
        std::wstring rel;
        if (!mount || mount->id != node.mount_id || !HostRelative(node.guest, *mount, &rel)) {
            return Kernel::kENOENT; // the table changed between the two steps
        }
        if (mount->layers.size() == 1) {
            folders.push_back(node.host);
        } else {
            for (const Layer& layer : mount->layers) {
                std::wstring host = Join(layer.root, rel);
                Probe p = ProbeHost(host, rel);
                if (p.match == Match::None && layer.case_sensitive && !rel.empty()) {
                    host = FoldedSearch(layer.root, rel);
                    p = host.empty() ? Probe{} : ProbeHost(host, std::wstring{});
                }
                if (p.match != Match::None && p.is_directory) {
                    folders.push_back(std::move(host));
                }
            }
        }
    }

    std::unordered_set<std::string> seen;
    for (const std::wstring& folder : folders) {
        std::wstring pattern = folder;
        if (pattern.back() != L'\\') {
            pattern.push_back(L'\\');
        }
        pattern.push_back(L'*');
        WIN32_FIND_DATAW data{};
        const HANDLE find = FindFirstFileExW(pattern.c_str(), FindExInfoBasic, &data,
                                             FindExSearchNameMatch, nullptr,
                                             FIND_FIRST_EX_LARGE_FETCH);
        if (find == INVALID_HANDLE_VALUE) {
            const DWORD e = GetLastError();
            if (e != ERROR_FILE_NOT_FOUND) {
                LOG_WARN(kLog, "cannot list %s: Windows error %lu", WideToUtf8(folder).c_str(), e);
            }
            continue;
        }
        do {
            const std::wstring_view wide(data.cFileName);
            if (wide == L"." || wide == L"..") {
                continue;
            }
            std::string name = WideToUtf8(wide);
            if (name.empty() || name.size() > kMaxNameBytes) {
                LOG_WARN(kLog, "entry of %s skipped: its name does not fit a PS4 directory entry",
                         node.guest.c_str());
                continue;
            }
            if (!seen.insert(name).second) {
                continue; // an upper layer already has it
            }
            DirEntry entry;
            entry.name = std::move(name);
            entry.is_directory = (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
            out->push_back(std::move(entry));
        } while (FindNextFileW(find, &data));
        FindClose(find);
    }
    std::sort(out->begin(), out->end(),
              [](const DirEntry& a, const DirEntry& b) { return a.name < b.name; });
    return 0;
}

bool ReadWhole(std::string_view path, std::vector<u8>* out) {
    out->clear();
    Node node;
    if (Lookup(path, &node) != 0 || node.kind != Kind::File) {
        return false;
    }
    const HANDLE h = CreateFileW(node.host.c_str(), GENERIC_READ,
                                 FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                                 OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        return false;
    }
    LARGE_INTEGER size{};
    bool ok = GetFileSizeEx(h, &size) != 0 && size.QuadPart >= 0 && size.QuadPart <= 0x7FFF'FFFF;
    if (ok) {
        out->resize(static_cast<size_t>(size.QuadPart));
        size_t done = 0;
        while (done < out->size()) {
            DWORD got = 0;
            if (!ReadFile(h, out->data() + done, static_cast<DWORD>(out->size() - done), &got,
                          nullptr) ||
                got == 0) {
                ok = false;
                break;
            }
            done += got;
        }
    }
    CloseHandle(h);
    if (!ok) {
        out->clear();
    }
    return ok;
}

s32 ErrnoFromWin32(u32 code) {
    switch (code) {
    case ERROR_SUCCESS:
        return 0;
    case ERROR_FILE_NOT_FOUND:
    case ERROR_PATH_NOT_FOUND:
    case ERROR_INVALID_NAME:
    case ERROR_BAD_PATHNAME:
    case ERROR_BAD_NETPATH:
    case ERROR_INVALID_DRIVE:
        return Kernel::kENOENT;
    case ERROR_ACCESS_DENIED:
        return Kernel::kEACCES;
    case ERROR_WRITE_PROTECT:
        return Kernel::kEROFS;
    case ERROR_SHARING_VIOLATION:
    case ERROR_LOCK_VIOLATION:
        return Kernel::kEBUSY;
    case ERROR_ALREADY_EXISTS:
    case ERROR_FILE_EXISTS:
        return Kernel::kEEXIST;
    case ERROR_DISK_FULL:
    case ERROR_HANDLE_DISK_FULL:
        return Kernel::kENOSPC;
    case ERROR_DIR_NOT_EMPTY:
        return Kernel::kENOTEMPTY;
    case ERROR_DIRECTORY:
        return Kernel::kENOTDIR;
    case ERROR_NOACCESS:
    case ERROR_INVALID_USER_BUFFER:
        return Kernel::kEFAULT;
    case ERROR_INVALID_HANDLE:
        return Kernel::kEBADF;
    case ERROR_NOT_ENOUGH_MEMORY:
    case ERROR_OUTOFMEMORY:
        return Kernel::kENOMEM;
    case ERROR_TOO_MANY_OPEN_FILES:
        return Kernel::kEMFILE;
    case ERROR_NOT_SAME_DEVICE:
        return Kernel::kEXDEV;
    case ERROR_INVALID_PARAMETER:
    case ERROR_NEGATIVE_SEEK:
        return Kernel::kEINVAL;
    case ERROR_FILE_TOO_LARGE:
        return Kernel::kEFBIG;
    default:
        return Kernel::kEIO;
    }
}

} // namespace Vfs
