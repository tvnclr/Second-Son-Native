// SPDX-License-Identifier: GPL-3.0-or-later
#include "host/vk.h"

#include <cstdio>

namespace Vk {

#define SSN_VK_DEFINE(name) PFN_##name name = nullptr;
SSN_VK_GLOBAL_FUNCTIONS(SSN_VK_DEFINE)
SSN_VK_INSTANCE_FUNCTIONS(SSN_VK_DEFINE)
SSN_VK_DEVICE_FUNCTIONS(SSN_VK_DEFINE)
SSN_VK_INSTANCE_OPTIONAL_FUNCTIONS(SSN_VK_DEFINE)
SSN_VK_DEVICE_OPTIONAL_FUNCTIONS(SSN_VK_DEFINE)
#undef SSN_VK_DEFINE

namespace {
PFN_vkGetInstanceProcAddr g_get_instance_proc = nullptr;

void Missing(std::string* error, const char* name) {
    if (error != nullptr) {
        *error = std::string("the Vulkan driver has no function ") + name;
    }
}
} // namespace

bool LoadGlobal(std::string* error) {
    if (g_get_instance_proc != nullptr) {
        return true;
    }
    const HMODULE library = LoadLibraryW(L"vulkan-1.dll");
    if (library == nullptr) {
        if (error != nullptr) {
            *error = "vulkan-1.dll not found: no graphics driver with Vulkan is installed";
        }
        return false;
    }
    g_get_instance_proc = reinterpret_cast<PFN_vkGetInstanceProcAddr>(
        reinterpret_cast<void*>(GetProcAddress(library, "vkGetInstanceProcAddr")));
    if (g_get_instance_proc == nullptr) {
        Missing(error, "vkGetInstanceProcAddr");
        return false;
    }
#define SSN_VK_LOAD(name)                                                                          \
    name = reinterpret_cast<PFN_##name>(g_get_instance_proc(nullptr, #name));                      \
    if (name == nullptr) {                                                                         \
        Missing(error, #name);                                                                     \
        return false;                                                                              \
    }
    SSN_VK_GLOBAL_FUNCTIONS(SSN_VK_LOAD)
#undef SSN_VK_LOAD
    return true;
}

PFN_vkGetInstanceProcAddr GetInstanceProcAddr() {
    return g_get_instance_proc;
}

bool LoadInstance(VkInstance instance, std::string* error) {
#define SSN_VK_LOAD(name)                                                                          \
    name = reinterpret_cast<PFN_##name>(g_get_instance_proc(instance, #name));                     \
    if (name == nullptr) {                                                                         \
        Missing(error, #name);                                                                     \
        return false;                                                                              \
    }
    SSN_VK_INSTANCE_FUNCTIONS(SSN_VK_LOAD)
#undef SSN_VK_LOAD
#define SSN_VK_LOAD(name) name = reinterpret_cast<PFN_##name>(g_get_instance_proc(instance, #name));
    SSN_VK_INSTANCE_OPTIONAL_FUNCTIONS(SSN_VK_LOAD)
#undef SSN_VK_LOAD
    return true;
}

bool LoadDevice(VkDevice device, std::string* error) {
#define SSN_VK_LOAD(name)                                                                          \
    name = reinterpret_cast<PFN_##name>(vkGetDeviceProcAddr(device, #name));                       \
    if (name == nullptr) {                                                                         \
        Missing(error, #name);                                                                     \
        return false;                                                                              \
    }
    SSN_VK_DEVICE_FUNCTIONS(SSN_VK_LOAD)
#undef SSN_VK_LOAD
#define SSN_VK_LOAD(name) name = reinterpret_cast<PFN_##name>(vkGetDeviceProcAddr(device, #name));
    SSN_VK_DEVICE_OPTIONAL_FUNCTIONS(SSN_VK_LOAD)
#undef SSN_VK_LOAD
    return true;
}

const char* ResultName(VkResult result) {
    switch (result) {
    case VK_SUCCESS: return "VK_SUCCESS";
    case VK_NOT_READY: return "VK_NOT_READY";
    case VK_TIMEOUT: return "VK_TIMEOUT";
    case VK_INCOMPLETE: return "VK_INCOMPLETE";
    case VK_SUBOPTIMAL_KHR: return "VK_SUBOPTIMAL_KHR";
    case VK_ERROR_OUT_OF_HOST_MEMORY: return "VK_ERROR_OUT_OF_HOST_MEMORY";
    case VK_ERROR_OUT_OF_DEVICE_MEMORY: return "VK_ERROR_OUT_OF_DEVICE_MEMORY";
    case VK_ERROR_INITIALIZATION_FAILED: return "VK_ERROR_INITIALIZATION_FAILED";
    case VK_ERROR_DEVICE_LOST: return "VK_ERROR_DEVICE_LOST";
    case VK_ERROR_LAYER_NOT_PRESENT: return "VK_ERROR_LAYER_NOT_PRESENT";
    case VK_ERROR_EXTENSION_NOT_PRESENT: return "VK_ERROR_EXTENSION_NOT_PRESENT";
    case VK_ERROR_FEATURE_NOT_PRESENT: return "VK_ERROR_FEATURE_NOT_PRESENT";
    case VK_ERROR_INCOMPATIBLE_DRIVER: return "VK_ERROR_INCOMPATIBLE_DRIVER";
    case VK_ERROR_SURFACE_LOST_KHR: return "VK_ERROR_SURFACE_LOST_KHR";
    case VK_ERROR_NATIVE_WINDOW_IN_USE_KHR: return "VK_ERROR_NATIVE_WINDOW_IN_USE_KHR";
    case VK_ERROR_OUT_OF_DATE_KHR: return "VK_ERROR_OUT_OF_DATE_KHR";
    default: {
        static thread_local char text[32];
        std::snprintf(text, sizeof(text), "VkResult %d", static_cast<int>(result));
        return text;
    }
    }
}

} // namespace Vk
