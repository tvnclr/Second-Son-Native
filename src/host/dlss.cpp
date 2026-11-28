// SPDX-License-Identifier: GPL-3.0-or-later
#include "host/dlss.h"

#include <atomic>
#include <cstdio>
#include <cstring>
#include <string>
#include <thread>

#include "base/log.h"
#include "core/runtime.h"
#include "ssn_dlss.h"

namespace Host::Dlss {
namespace {

constexpr const char* kLog = "dlss";
// The size of the game's finished picture (the HUD's size), for the sizes logged at the start.
constexpr u32 kGameWidth = 1920;
constexpr u32 kGameHeight = 1080;

struct State {
    bool tried = false;
    const SsnDlssApi* api = nullptr;
    bool instance_ok = false;
    bool device_ok = false;
    std::atomic<bool> ready{false}; // a try on its own thread sets it (BeginTry)
    SsnDlssDevice handles{}; // what Start was given: StartAgain uses it (owner, 28/11: "ele tenta pelo menos?")
    bool have_handles = false;
    u32 starts = 0;          // tries so far (dlss_test_start_fails makes the first ones fail)
    SsnDlssExtensions instance_extensions{};
    SsnDlssExtensions device_extensions{};
    std::wstring data_dir;
};

State g_state;

void OnLine(const char* line) {
    LOG_INFO(kLog, "%s", line);
}

const char* ModeName(u32 mode) {
    switch (mode) {
    case SSN_DLSS_DLAA: return "DLAA";
    case SSN_DLSS_QUALITY: return "quality";
    case SSN_DLSS_BALANCED: return "balanced";
    case SSN_DLSS_PERFORMANCE: return "performance";
    case SSN_DLSS_ULTRA_PERFORMANCE: return "ultra performance";
    default: return "off";
    }
}

std::wstring ProgramDir() {
    wchar_t path[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, path, MAX_PATH);
    std::wstring dir(path);
    const size_t slash = dir.find_last_of(L"\\/");
    return slash == std::wstring::npos ? L"." : dir.substr(0, slash);
}

std::string Names(const SsnDlssExtensions& list) {
    std::string text;
    for (u32 i = 0; i < list.count; ++i) {
        text += i == 0 ? "" : ", ";
        text += list.names[i];
    }
    return text.empty() ? "none" : text;
}

const SsnDlssApi* Load() {
    State& s = g_state;
    if (s.tried) {
        return s.api;
    }
    s.tried = true;
    const Config::Settings& settings = Config::Get();
    if (settings.dlss == SSN_DLSS_OFF) {
        return nullptr;
    }
    if (settings.dlss == SSN_DLSS_DLAA) {
        LOG_WARN(kLog, "dlss=dlaa: DLAA needs the scene at full size, which the port does not complete yet: the game "
                       "runs without DLSS");
        return nullptr;
    }
    if (!settings.dlss_files) {
        LOG_WARN(kLog, "dlss is on in the settings, but ssn_dlss.dll (next to the program) or nvngx_dlss.dll (in "
                       "dlss_dir or next to the program) is missing: the game runs without DLSS, at its own size");
        return nullptr;
    }
    const std::wstring bridge = ProgramDir() + L"\\ssn_dlss.dll";
    const HMODULE module = LoadLibraryExW(bridge.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
    if (module == nullptr) {
        LOG_WARN(kLog, "dlss is on in the settings, but the bridge ssn_dlss.dll did not load (Windows error %lu; "
                       "it is built when tools\\fetch-deps.ps1 -Dlss has run): the game runs without DLSS",
                 GetLastError());
        return nullptr;
    }
    const auto get = reinterpret_cast<PFN_SsnDlssGetApi>(
        reinterpret_cast<void*>(GetProcAddress(module, SSN_DLSS_EXPORT_NAME)));
    const SsnDlssApi* api = get != nullptr ? get(SSN_DLSS_INTERFACE_VERSION) : nullptr;
    if (api == nullptr) {
        LOG_WARN(kLog, "the bridge ssn_dlss.dll does not speak interface version %u: the game runs without DLSS",
                 SSN_DLSS_INTERFACE_VERSION);
        return nullptr;
    }
    s.data_dir = settings.root_dir + L"\\local\\logs\\ngx";
    CreateDirectoryW(s.data_dir.c_str(), nullptr);
    SsnDlssSetup setup{};
    setup.dll_dir = settings.dlss_dir.empty() ? nullptr : settings.dlss_dir.c_str();
    setup.data_dir = s.data_dir.c_str();
    setup.log = &OnLine;
    setup.verbose = settings.dlss_verbose ? 1 : 0;
    api->setup(&setup);
    s.api = api;
    return api;
}

bool Offered(const std::vector<VkExtensionProperties>& offered, const char* name) {
    for (const VkExtensionProperties& extension : offered) {
        if (std::strcmp(extension.extensionName, name) == 0) {
            return true;
        }
    }
    return false;
}

void AddMissing(const SsnDlssExtensions& list, std::vector<const char*>* extensions) {
    for (u32 i = 0; i < list.count; ++i) {
        bool present = false;
        for (const char* name : *extensions) {
            present = present || std::strcmp(name, list.names[i]) == 0;
        }
        if (!present) {
            extensions->push_back(list.names[i]);
        }
    }
}

} // namespace

void AddInstanceExtensions(std::vector<const char*>* extensions) {
    State& s = g_state;
    const SsnDlssApi* api = Load();
    if (api == nullptr || !api->instance_extensions(&s.instance_extensions)) {
        return;
    }
    u32 count = 0;
    Vk::vkEnumerateInstanceExtensionProperties(nullptr, &count, nullptr);
    std::vector<VkExtensionProperties> offered(count);
    Vk::vkEnumerateInstanceExtensionProperties(nullptr, &count, offered.data());
    for (u32 i = 0; i < s.instance_extensions.count; ++i) {
        if (!Offered(offered, s.instance_extensions.names[i])) {
            LOG_WARN(kLog, "the Vulkan loader lacks %s, which DLSS needs: the game runs without DLSS",
                     s.instance_extensions.names[i]);
            return;
        }
    }
    AddMissing(s.instance_extensions, extensions);
    s.instance_ok = true;
    LOG_INFO(kLog, "instance extensions for DLSS: %s", Names(s.instance_extensions).c_str());
}

bool AddDeviceExtensions(VkInstance instance, VkPhysicalDevice physical,
                         const std::vector<VkExtensionProperties>& offered,
                         std::vector<const char*>* extensions) {
    State& s = g_state;
    if (s.api == nullptr || !s.instance_ok ||
        !s.api->device_extensions(instance, physical, &s.device_extensions)) {
        return false;
    }
    for (u32 i = 0; i < s.device_extensions.count; ++i) {
        if (!Offered(offered, s.device_extensions.names[i])) {
            LOG_WARN(kLog, "the graphics card lacks %s, which DLSS needs: the game runs without DLSS",
                     s.device_extensions.names[i]);
            return false;
        }
    }
    AddMissing(s.device_extensions, extensions);
    s.device_ok = true;
    LOG_INFO(kLog, "device extensions for DLSS: %s", Names(s.device_extensions).c_str());
    return true;
}

void Start(VkInstance instance, VkPhysicalDevice physical, VkDevice device) {
    State& s = g_state;
    if (s.api == nullptr || !s.device_ok) {
        return;
    }
    SsnDlssDevice handles{};
    handles.instance = instance;
    handles.physical = physical;
    handles.device = device;
    handles.get_instance_proc = Vk::GetInstanceProcAddr();
    handles.get_device_proc = Vk::vkGetDeviceProcAddr;
    s.handles = handles;
    s.have_handles = true;
    ++s.starts;
    if (s.starts <= Config::Get().dlss_test_start_fails) {
        LOG_WARN(kLog, "dlss_test_start_fails: start %u made to fail", s.starts);
        s.ready = false;
    } else {
        s.ready = s.api->start(&handles) != 0;
    }
    if (!s.ready) {
        LOG_WARN(kLog, "DLSS did not start: the game runs without it for now (it is tried again)");
        return;
    }
    const u32 mode = Config::Get().dlss;
    std::string sizes;
    for (u32 each = SSN_DLSS_DLAA; each <= SSN_DLSS_ULTRA_PERFORMANCE; ++each) {
        SsnDlssSizes size{};
        if (s.api->render_size(kGameWidth, kGameHeight, static_cast<int>(each), &size)) {
            char text[96];
            std::snprintf(text, sizeof(text), "%s%s %ux%u", sizes.empty() ? "" : ", ", ModeName(each),
                          size.width, size.height);
            sizes += text;
        }
    }
    LOG_INFO(kLog, "DLSS is ready on the port's device; mode %s. Render sizes for %ux%u: %s", ModeName(mode),
             kGameWidth, kGameHeight, sizes.c_str());
}

bool Ready() {
    // dlss_test_unready: a test run as if the bridge had failed after loading (the game's FXAA must come back)
    static const bool unready = Config::Get().dlss_test_unready;
    return g_state.ready && !unready;
}

bool StartAgain() {
    State& s = g_state;
    if (s.ready) {
        return true;
    }
    if (s.api == nullptr || !s.device_ok || !s.have_handles) {
        return false; // nothing to start: no bridge, or the card lacks what DLSS needs
    }
    ++s.starts;
    if (s.starts <= Config::Get().dlss_test_start_fails) {
        LOG_WARN(kLog, "dlss_test_start_fails: start %u made to fail", s.starts);
        return false;
    }
    s.ready = s.api->start(&s.handles) != 0; // the bridge cleans up after a failed start: safe again
    LOG_INFO(kLog, "DLSS start, try %u: %s", s.starts, s.ready ? "it runs now" : "failed again");
    return s.ready;
}

bool Restart() {
    State& s = g_state;
    if (s.api == nullptr || !s.device_ok || !s.have_handles) {
        return false;
    }
    if (s.ready) {
        s.api->stop(); // NGX and its feature released (not used for seconds: DLSS was off), then started anew
        s.ready = false;
    }
    return StartAgain();
}

namespace {
std::atomic<int> g_trying{0};       // 0 none, 1 a try runs on its own thread, 2 it ended
std::atomic<bool> g_tried_ok{false};
} // namespace

bool BeginTry(bool restart) {
    int idle = 0;
    if (!g_trying.compare_exchange_strong(idle, 1)) {
        return false;
    }
    // NGX takes about two seconds to start (28/11/2026, measured at a try during play): on its own
    // thread, while the game goes on with its own anti-aliasing (Secundario's review of cd383e8).
    // Detached: the port ends with TerminateProcess (Runtime::Shutdown), no destructor runs under it.
    try { // no exception into the game's call (AGENTS.md; Secundario's review of e570801)
        std::thread([restart] {
            const bool ok = restart ? Restart() : StartAgain();
            g_tried_ok.store(ok);
            g_trying.store(2);
        }).detach();
    } catch (const std::exception&) {
        g_trying.store(0);
        return false;
    }
    return true;
}

int TryResult() {
    if (g_trying.load() != 2) {
        return -1;
    }
    g_trying.store(0);
    return g_tried_ok.load() ? 1 : 0;
}

bool Evaluate(SsnDlssFrame* frame) {
    State& s = g_state;
    if (!s.ready) {
        return false;
    }
    // dlss_test_fail_at / dlss_test_fail_for: evaluations fail for a stretch of seconds of the run
    // (the proof that DLSS comes back after failing during play).
    if (const u32 at = Config::Get().dlss_test_fail_at; at != 0) {
        const u64 now = Log::Milliseconds();
        if (now >= 1000ull * at && now < 1000ull * (at + Config::Get().dlss_test_fail_for)) {
            return false;
        }
    }
    frame->mode = static_cast<int>(Config::Get().dlss);
    frame->preset = static_cast<int>(Config::Get().dlss_preset);
    return s.api->evaluate(frame) != 0;
}

} // namespace Host::Dlss
