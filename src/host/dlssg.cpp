// SPDX-License-Identifier: GPL-3.0-or-later
#include "host/dlssg.h"

#include <cstring>
#include <string>

#include "base/log.h"
#include "core/runtime.h"

namespace Host::Dlssg {
namespace {

constexpr const char* kLog = "dlss.fg";

struct State {
    bool tried = false;
    const SsnDlssgApi* api = nullptr;
    bool failed = false;     // a step could not be done: frame generation does not start (why)
    std::string why;
    SsnDlssgNames instance_extensions{};
    SsnDlssgDeviceNeeds needs{};
    bool needs_ok = false;
    bool queues_placed = false;
    u32 compute_family = 0, compute_first = 0;
    bool device_ok = false;
    bool started = false;
};

State g_state;

void OnLine(const char* line) {
    LOG_INFO(kLog, "%s", line);
}

void Refuse(const std::string& why) {
    State& s = g_state;
    if (!s.failed) {
        s.failed = true;
        s.why = why;
        LOG_WARN(kLog, "DLSS Frame Generation cannot run: %s", why.c_str());
    }
}

// The bridge's own reason, after a call of it failed.
void RefuseWithBridgeReason(const char* fallback) {
    const char* why = g_state.api != nullptr ? g_state.api->why() : nullptr;
    Refuse(why != nullptr && why[0] != '\0' ? why : fallback);
}

// ssn_dlssg.dll, beside the program, loaded once.
const SsnDlssgApi* Load() {
    State& s = g_state;
    if (s.tried) {
        return s.api;
    }
    s.tried = true;
    wchar_t program[MAX_PATH]{};
    const DWORD length = GetModuleFileNameW(nullptr, program, MAX_PATH);
    if (length == 0 || length >= MAX_PATH) {
        Refuse("the program's folder is not known");
        return nullptr;
    }
    std::wstring bridge(program, length);
    bridge.resize(bridge.find_last_of(L"\\/") + 1);
    bridge += L"ssn_dlssg.dll";
    const HMODULE module =
        LoadLibraryExW(bridge.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
    if (module == nullptr) {
        Refuse("ssn_dlssg.dll is not beside the program (or could not be loaded, Windows error " +
               std::to_string(GetLastError()) + ")");
        return nullptr;
    }
    const auto get = reinterpret_cast<PFN_SsnDlssgGetApi>(
        reinterpret_cast<void*>(GetProcAddress(module, SSN_DLSSG_EXPORT_NAME)));
    const SsnDlssgApi* api = get == nullptr ? nullptr : get(SSN_DLSSG_INTERFACE_VERSION);
    const SsnFsrFgApi* fg = api == nullptr ? nullptr : api->frame_generation;
    if (api == nullptr || api->version != SSN_DLSSG_INTERFACE_VERSION || !api->init || !api->device_needs ||
        !api->add_features || !api->set_device || !api->why || fg == nullptr ||
        fg->version != SSN_FSR_FG_INTERFACE_VERSION || !fg->start || !fg->wait || !fg->resize || !fg->prepare ||
        !fg->frame || !fg->presents) {
        Refuse("ssn_dlssg.dll does not provide interface " + std::to_string(SSN_DLSSG_INTERFACE_VERSION));
        return nullptr;
    }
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

void AddMissing(const SsnDlssgNames& list, std::vector<const char*>* extensions) {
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

std::string Names(const SsnDlssgNames& list) {
    std::string text;
    for (u32 i = 0; i < list.count; ++i) {
        text += i == 0 ? "" : ", ";
        text += list.names[i];
    }
    return text.empty() ? "none" : text;
}

} // namespace

bool Wanted() {
    return Config::Get().frame_generation == 2;
}

void AddInstanceExtensions(std::vector<const char*>* extensions) {
    State& s = g_state;
    if (!Wanted()) {
        return;
    }
    const SsnDlssgApi* api = Load();
    if (api == nullptr) {
        return;
    }
    SsnDlssgInit init{};
    init.log = &OnLine;
    init.reflex = static_cast<int>(Config::Get().frame_generation_reflex);
    if (api->init(&init, &s.instance_extensions) == 0) {
        RefuseWithBridgeReason("Streamline did not start");
        return;
    }
    u32 count = 0;
    Vk::vkEnumerateInstanceExtensionProperties(nullptr, &count, nullptr);
    std::vector<VkExtensionProperties> offered(count);
    Vk::vkEnumerateInstanceExtensionProperties(nullptr, &count, offered.data());
    for (u32 i = 0; i < s.instance_extensions.count; ++i) {
        if (!Offered(offered, s.instance_extensions.names[i])) {
            Refuse(std::string("the Vulkan loader lacks ") + s.instance_extensions.names[i] + ", which it needs");
            return;
        }
    }
    AddMissing(s.instance_extensions, extensions);
    LOG_INFO(kLog, "instance extensions for DLSS Frame Generation: %s", Names(s.instance_extensions).c_str());
}

Queues DeviceQueues(VkPhysicalDevice physical) {
    State& s = g_state;
    if (!Wanted() || s.failed || s.api == nullptr) {
        return {};
    }
    if (s.api->device_needs(physical, &s.needs) == 0) {
        RefuseWithBridgeReason("the card cannot run it");
        return {};
    }
    s.needs_ok = true;
    return {s.needs.graphics_queues, s.needs.compute_queues};
}

void PlaceQueues(bool placed, u32 compute_family, u32 compute_first) {
    State& s = g_state;
    if (!s.needs_ok || s.failed) {
        return;
    }
    if (!placed) {
        Refuse("the graphics card's queue families have no room for the queues Streamline needs (" +
               std::to_string(s.needs.graphics_queues) + " graphics, " + std::to_string(s.needs.compute_queues) +
               " compute)");
        return;
    }
    s.queues_placed = true;
    s.compute_family = compute_family;
    s.compute_first = compute_first;
}

void AddDeviceNeeds(const std::vector<VkExtensionProperties>& offered, std::vector<const char*>* extensions,
                    VkPhysicalDeviceVulkan12Features* features12, const VkPhysicalDeviceVulkan12Features& offered12,
                    VkPhysicalDeviceVulkan13Features* features13, const VkPhysicalDeviceVulkan13Features& offered13) {
    State& s = g_state;
    if (!s.queues_placed || s.failed) {
        return;
    }
    for (u32 i = 0; i < s.needs.device_extensions.count; ++i) {
        if (!Offered(offered, s.needs.device_extensions.names[i])) {
            Refuse(std::string("the graphics card lacks ") + s.needs.device_extensions.names[i] + ", which it needs");
            return;
        }
    }
    if (s.api->add_features(features12, &offered12, features13, &offered13) == 0) {
        RefuseWithBridgeReason("the card lacks a Vulkan feature it needs");
        return;
    }
    AddMissing(s.needs.device_extensions, extensions);
    // Streamline makes private data slots (vkCreatePrivateDataSlot) without asking for the feature
    // (validation, card test of 05/12/2026).
    features13->privateData = offered13.privateData;
    s.device_ok = true;
    LOG_INFO(kLog, "device extensions for DLSS Frame Generation: %s; %u more graphics queue(s), %u compute queue(s) "
                   "from %u of family %u",
             Names(s.needs.device_extensions).c_str(), s.needs.graphics_queues, s.needs.compute_queues,
             s.compute_first, s.compute_family);
}

void Start(VkInstance instance, VkPhysicalDevice physical, VkDevice device, u32 graphics_family) {
    State& s = g_state;
    if (!s.device_ok || s.failed) {
        return;
    }
    SsnDlssgDevice info{};
    info.instance = instance;
    info.physical = physical;
    info.device = device;
    info.graphics_family = graphics_family;
    info.graphics_first = 1; // after the port's own queue
    info.compute_family = s.compute_family;
    info.compute_first = s.compute_first;
    if (s.api->set_device(&info) == 0) {
        RefuseWithBridgeReason("Streamline did not take the device");
        return;
    }
    s.started = true;
}

const SsnFsrFgApi* Api() {
    const State& s = g_state;
    return s.started && !s.failed ? s.api->frame_generation : nullptr;
}

const char* Why() {
    const State& s = g_state;
    if (!s.why.empty()) {
        return s.why.c_str();
    }
    return Wanted() ? "Streamline was not started on the device" : "the setting is not dlss";
}

} // namespace Host::Dlssg
