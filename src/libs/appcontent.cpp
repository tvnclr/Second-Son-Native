// SPDX-License-Identifier: GPL-3.0-or-later
// libSceAppContent: what the console knows about the game's own content, above all its add-ons
// (additional content bought for the game, "DLC"), and the game's parameters.
//
// The game imports two functions (local\analysis\census.md): sceAppContentInitialize once at the
// start, and sceAppContentGetAddcontInfo, which it calls for eight add-on labels in turn (twice in
// a start): UNLOCKAPPLICATIO and the seven unlocks of the costumes (UNLOCKCOLEJACKET,
// UNLOCKCOLEMISSIO, UNLOCKVESTHANDPR, UNLOCKVESTEXIST0, UNLOCKVESTJOS000, UNLOCKVESTPENNYA,
// UNLOCKVESTSKELET). It zeroes the answer before each call and counts an add-on as the player's
// when the call returns 0 with the status 0 or 4 (eboot.bin+0x571a96 in the EU update 1.07): until
// this file, the import stub's 0 made it count all eight as the player's. UNLOCKAPPLICATIO is
// always answered owned (see sceAppContentGetAddcontInfo).
//
// The add-ons come from the setting dlc_dir: a folder with their package files (*.pkg). Only each
// package's header is read: an add-on counts when its content id names this copy's title id
// (Runtime::TitleId). Not covered: an add-on's data (sceAppContentAddcontMount; the game does not
// import it, and its add-ons are licences without data), the download queue, the system event that
// says the add-ons changed (libs/systemservice.cpp queues none), temporary and shared data, the
// game's parameters (sceAppContentAppParamGetInt: not imported).
#include <algorithm>
#include <cstddef>
#include <cstring>
#include <mutex>
#include <set>
#include <string>
#include <vector>

#include <windows.h>

#include "base/log.h"
#include "base/types.h"
#include "core/runtime.h"
#include "hle/hle.h"
#include "libs/syslib_util.h"

namespace {

constexpr char kChannel[] = "lib.appcontent";

// Error codes of the library (facility 0x80D9).
constexpr s32 kErrParameter = static_cast<s32>(0x80D90002);
constexpr s32 kErrBusy = static_cast<s32>(0x80D90003);         // initialised already
constexpr s32 kErrNoEntitlement = static_cast<s32>(0x80D90007); // the player does not own that add-on

// SceNpUnifiedEntitlementLabel: an add-on's label, up to 16 characters and a zero, then padding.
constexpr u32 kLabelChars = 16;
struct EntitlementLabel {
    char data[kLabelChars + 1];
    char padding[3];
};
static_assert(sizeof(EntitlementLabel) == 20);

// SceAppContentAddcontDownloadStatus.
enum AddcontStatus : u32 {
    kNoExtraData = 0,       // a licence only: the add-on has no data to install
    kNoInQueue = 1,         // has data, not downloaded and not queued
    kDownloading = 2,
    kDownloadSuspended = 3,
    kInstalled = 4,         // has data, installed
};

// SceAppContentAddcontInfo.
struct AddcontInfo {
    EntitlementLabel entitlement_label;
    u32 status; // AddcontStatus
};
static_assert(sizeof(AddcontInfo) == 24);
static_assert(offsetof(AddcontInfo, status) == 20);

// SceAppContentInitParam and SceAppContentBootParam: reserved fields and the boot attributes. The
// game passes both zeroed and reads neither afterwards.
struct InitParam {
    u8 reserved[32];
};
static_assert(sizeof(InitParam) == 32);
struct BootParam {
    u8 reserved1[4];
    u32 attr;
    u8 reserved2[32];
};
static_assert(sizeof(BootParam) == 40);

// The header of a PlayStation package file (.pkg), big-endian: the magic "\x7FCNT" at 0, the
// content id at 0x40 (36 characters: "UP9000-CUSA00223_00-UNLOCKCOLEJACKET", the service id, the
// title id, "_00-", the label), the content type at 0x74 (27 for the seven add-ons of the US copy,
// 1 MiB each: a licence without data).
constexpr size_t kPkgHeaderBytes = 0x80;
constexpr size_t kPkgContentId = 0x40;
constexpr size_t kPkgContentIdChars = 36;
constexpr size_t kPkgContentType = 0x74;
constexpr u32 kContentTypeLicence = 27;
// Places in a content id: the title id from 7 (9 characters), the label from 20.
constexpr size_t kIdTitle = 7;
constexpr size_t kIdTitleChars = 9;
constexpr size_t kIdLabel = 20;

struct AddOn {
    std::string label;      // "UNLOCKCOLEJACKET"
    std::string content_id; // "UP9000-CUSA00223_00-UNLOCKCOLEJACKET"
    u32 status = kNoExtraData;
};

std::string Utf8(const std::wstring& wide) {
    if (wide.empty()) {
        return {};
    }
    const int length = static_cast<int>(wide.size());
    const int need = WideCharToMultiByte(CP_UTF8, 0, wide.data(), length, nullptr, 0, nullptr, nullptr);
    std::string out(static_cast<size_t>(need > 0 ? need : 0), '\0');
    if (need > 0) {
        WideCharToMultiByte(CP_UTF8, 0, wide.data(), length, out.data(), need, nullptr, nullptr);
    }
    return out;
}

// The first bytes of a file; empty when it cannot be read that far.
std::string ReadHeader(const std::wstring& path) {
    const HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                 nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        return {};
    }
    std::string header(kPkgHeaderBytes, '\0');
    DWORD got = 0;
    const bool read = ReadFile(h, header.data(), static_cast<DWORD>(header.size()), &got, nullptr) != 0;
    CloseHandle(h);
    if (!read || got != header.size()) {
        return {};
    }
    return header;
}

// The add-ons of dlc_dir that belong to this copy, read once.
std::vector<AddOn> ReadAddOns() {
    std::vector<AddOn> found;
    const std::wstring& dir = Config::Get().dlc_dir;
    if (dir.empty()) {
        LOG_INFO(kChannel, "no dlc_dir: the game has no add-ons");
        return found;
    }
    const std::string title = Runtime::TitleId();
    WIN32_FIND_DATAW entry{};
    const HANDLE find = FindFirstFileExW((dir + L"\\*.pkg").c_str(), FindExInfoBasic, &entry, FindExSearchNameMatch,
                                         nullptr, 0);
    if (find == INVALID_HANDLE_VALUE) {
        LOG_WARN(kChannel, "dlc_dir %s: no package files there (Windows error %lu): the game has no add-ons",
                 Utf8(dir).c_str(), GetLastError());
        return found;
    }
    u32 other_copy = 0, not_add_on = 0;
    do {
        if (entry.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            continue;
        }
        const std::string file = Utf8(entry.cFileName);
        const std::string header = ReadHeader(dir + L"\\" + entry.cFileName);
        if (header.size() != kPkgHeaderBytes || header.compare(0, 4, "\x7F" "CNT") != 0) {
            LOG_WARN(kChannel, "dlc_dir: %s is not a package file: left out", file.c_str());
            ++not_add_on;
            continue;
        }
        std::string id = header.substr(kPkgContentId, kPkgContentIdChars);
        id.resize(std::strlen(id.c_str()));
        const u32 type = static_cast<u32>(static_cast<u8>(header[kPkgContentType])) << 24 |
                         static_cast<u32>(static_cast<u8>(header[kPkgContentType + 1])) << 16 |
                         static_cast<u32>(static_cast<u8>(header[kPkgContentType + 2])) << 8 |
                         static_cast<u32>(static_cast<u8>(header[kPkgContentType + 3]));
        if (id.size() <= kIdLabel || id[kIdTitle - 1] != '-' || id[kIdLabel - 1] != '-') {
            LOG_WARN(kChannel, "dlc_dir: %s has no add-on's content id (\"%s\"): left out", file.c_str(), id.c_str());
            ++not_add_on;
            continue;
        }
        AddOn add_on;
        add_on.content_id = id;
        add_on.label = id.substr(kIdLabel, kLabelChars);
        add_on.status = type == kContentTypeLicence ? kNoExtraData : kInstalled;
        const std::string for_title = id.substr(kIdTitle, kIdTitleChars);
        if (for_title != title) {
            LOG_INFO(kChannel, "add-on %s (%s) is for %s, not this copy (%s): left out", add_on.label.c_str(),
                     file.c_str(), for_title.c_str(), title.c_str());
            ++other_copy;
            continue;
        }
        if (std::any_of(found.begin(), found.end(), [&](const AddOn& a) { return a.label == add_on.label; })) {
            LOG_INFO(kChannel, "add-on %s (%s): already found in another file", add_on.label.c_str(), file.c_str());
            continue;
        }
        LOG_INFO(kChannel, "add-on %s: %s, content type %u (%s), from %s", add_on.label.c_str(), id.c_str(), type,
                 add_on.status == kNoExtraData ? "a licence without data" : "with data, taken as installed",
                 file.c_str());
        found.push_back(std::move(add_on));
    } while (FindNextFileW(find, &entry));
    FindClose(find);
    LOG_INFO(kChannel, "dlc_dir %s: %zu add-ons of this copy (%s), %u of another copy, %u other files",
             Utf8(dir).c_str(), found.size(), title.c_str(), other_copy, not_add_on);
    return found;
}

const std::vector<AddOn>& AddOns() {
    static const std::vector<AddOn> add_ons = ReadAddOns();
    return add_ons;
}

std::mutex g_mutex;
bool g_initialized = false;
std::set<std::string> g_asked; // labels already logged at Info

// The label the game passes, as text (at most 16 characters, a zero may end it earlier).
std::string LabelText(const EntitlementLabel* label) {
    return std::string(label->data, strnlen(label->data, kLabelChars));
}

// True the first time `label` is asked about: the answer goes to the log at Info, later at Debug.
bool FirstAsk(const std::string& label) {
    std::lock_guard lock(g_mutex);
    return g_asked.insert(label).second;
}

void Fill(AddcontInfo* info, const AddOn& add_on) {
    std::memset(info, 0, sizeof(*info));
    std::memcpy(info->entitlement_label.data, add_on.label.data(), std::min<size_t>(add_on.label.size(), kLabelChars));
    info->status = add_on.status;
}

// sceAppContentInitialize: starts the library; the console finds the game's add-ons then. Here the
// add-ons of dlc_dir are read. A second call answers "busy". The boot parameters are left as the
// game passed them (zero): what the console writes there is not known here.
PS4_ABI s32 sceAppContentInitialize(const InitParam* init_param, BootParam* boot_param) {
    {
        std::lock_guard lock(g_mutex);
        if (g_initialized) {
            LOG_WARN(kChannel, "sceAppContentInitialize: called again -> busy");
            return kErrBusy;
        }
        g_initialized = true;
    }
    const size_t count = AddOns().size();
    LOG_INFO(kChannel, "sceAppContentInitialize(init %p, boot %p) -> 0: %zu add-ons", static_cast<const void*>(init_param),
             static_cast<void*>(boot_param), count);
    return 0;
}
HLE_FUNCTION("libSceAppContent", "sceAppContentInitialize", sceAppContentInitialize);

// sceAppContentGetAddcontInfo: whether the player owns the add-on of this label, and its status.
// The service label (0 from this game) is not looked at: every add-on here is of service 0.
PS4_ABI s32 sceAppContentGetAddcontInfo(u32 service_label, const EntitlementLabel* label, AddcontInfo* info) {
    if (label == nullptr || info == nullptr) {
        SYSLIB_WARN_ONCE(kChannel, "sceAppContentGetAddcontInfo: null label or answer");
        return kErrParameter;
    }
    const std::string asked = LabelText(label);
    const bool first = FirstAsk(asked);
    for (const AddOn& add_on : AddOns()) {
        if (add_on.label == asked) {
            Fill(info, add_on);
            if (first) {
                LOG_INFO(kChannel, "sceAppContentGetAddcontInfo(service %u, \"%s\") -> 0: owned, status %u (%s)",
                         service_label, asked.c_str(), info->status,
                         info->status == kNoExtraData ? "no extra data" : "installed");
            } else {
                LOG_DEBUG(kChannel, "sceAppContentGetAddcontInfo(\"%s\") -> owned", asked.c_str());
            }
            return 0;
        }
    }
    // UNLOCKAPPLICATIO reads as the unlock of the full game from a trial (a guess: what the game
    // does with it was not traced). The port runs only a full copy (a disc and update 1.07), and
    // before 28/11 the import stub answered it owned through days of play: it stays owned, with or
    // without dlc_dir (review of 28/11, item 4), so no player gets a trial's limits.
    if (asked == "UNLOCKAPPLICATIO") {
        Fill(info, AddOn{asked, {}, kNoExtraData});
        if (first) {
            LOG_INFO(kChannel, "sceAppContentGetAddcontInfo(service %u, \"%s\") -> 0: owned (the full game)",
                     service_label, asked.c_str());
        }
        return 0;
    }
    if (first) {
        LOG_INFO(kChannel, "sceAppContentGetAddcontInfo(service %u, \"%s\") -> %#x: not owned", service_label,
                 asked.c_str(), static_cast<u32>(kErrNoEntitlement));
    } else {
        LOG_DEBUG(kChannel, "sceAppContentGetAddcontInfo(\"%s\") -> not owned", asked.c_str());
    }
    return kErrNoEntitlement;
}
HLE_FUNCTION("libSceAppContent", "sceAppContentGetAddcontInfo", sceAppContentGetAddcontInfo);

// sceAppContentGetAddcontInfoList: every add-on the player owns. With no list (or room for none)
// only their number goes to hit_num; otherwise up to list_num of them, and hit_num says how many
// were written. Not imported by this game.
PS4_ABI s32 sceAppContentGetAddcontInfoList(u32 service_label, AddcontInfo* list, u32 list_num, u32* hit_num) {
    const std::vector<AddOn>& add_ons = AddOns();
    if (list == nullptr || list_num == 0) {
        if (hit_num == nullptr) {
            SYSLIB_WARN_ONCE(kChannel, "sceAppContentGetAddcontInfoList: no list and no count");
            return kErrParameter;
        }
        *hit_num = static_cast<u32>(add_ons.size());
        SYSLIB_CALL(kChannel, "sceAppContentGetAddcontInfoList(service %u, count only) -> %u", service_label, *hit_num);
        return 0;
    }
    const u32 written = std::min<u32>(list_num, static_cast<u32>(add_ons.size()));
    for (u32 i = 0; i < written; ++i) {
        Fill(&list[i], add_ons[i]);
    }
    if (hit_num != nullptr) {
        *hit_num = written;
    }
    SYSLIB_CALL(kChannel, "sceAppContentGetAddcontInfoList(service %u, room %u) -> %u", service_label, list_num,
                written);
    return 0;
}
HLE_FUNCTION("libSceAppContent", "sceAppContentGetAddcontInfoList", sceAppContentGetAddcontInfoList);

} // namespace
