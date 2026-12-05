// SPDX-License-Identifier: MIT
#define VK_USE_PLATFORM_WIN32_KHR
#include <windows.h>
#include <vulkan/vulkan.h>

#include "ssn_dlssg.h"

#include <atomic>
#include <cmath>
#include <cstdarg>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <string>
#include <vector>

#include <sl.h>
#include <sl_consts.h>
#include <sl_dlss_g.h>
#include <sl_helpers_vk.h>
#include <sl_pcl.h>
#include <sl_reflex.h>
#include <sl_security.h>

namespace {

// Streamline's functions, from sl.interposer.dll (loaded at run time: the bridge links nothing of
// NVIDIA's, and the kit's helpers in sl_*.h, which need a linked interposer, are not used).
struct Streamline {
    HMODULE module = nullptr;
    PFun_slInit* Init = nullptr;
    PFun_slIsFeatureSupported* IsFeatureSupported = nullptr;
    PFun_slGetFeatureRequirements* GetFeatureRequirements = nullptr;
    PFun_slGetFeatureFunction* GetFeatureFunction = nullptr;
    PFun_slSetVulkanInfo* SetVulkanInfo = nullptr;
    PFun_slGetNewFrameToken* GetNewFrameToken = nullptr;
    PFun_slSetConstants* SetConstants = nullptr;
    PFun_slSetTagForFrame* SetTagForFrame = nullptr;
    PFun_slDLSSGSetOptions* DLSSGSetOptions = nullptr;
    PFun_slDLSSGGetState* DLSSGGetState = nullptr;
    PFun_slReflexSetOptions* ReflexSetOptions = nullptr;
    PFun_slReflexSleep* ReflexSleep = nullptr;
    PFun_slPCLSetMarker* PCLSetMarker = nullptr;
    PFN_vkGetDeviceProcAddr GetDeviceProcAddr = nullptr;
    PFN_vkGetInstanceProcAddr GetInstanceProcAddr = nullptr;
    // The calls Streamline must see (sl_hooks.h, "Mandatory - Vulkan"), from its own table.
    PFN_vkCreateSwapchainKHR CreateSwapchain = nullptr;
    PFN_vkDestroySwapchainKHR DestroySwapchain = nullptr;
    PFN_vkGetSwapchainImagesKHR GetSwapchainImages = nullptr;
    PFN_vkAcquireNextImageKHR AcquireNextImage = nullptr;
    PFN_vkQueuePresentKHR QueuePresent = nullptr;
    PFN_vkDeviceWaitIdle DeviceWaitIdle = nullptr;
    PFN_vkCreateWin32SurfaceKHR CreateWin32Surface = nullptr;
    PFN_vkDestroySurfaceKHR DestroySurface = nullptr;
};

Streamline g_sl;
void (*g_log)(const char* line) = nullptr;
std::string g_why;
int g_reflex = 0;
bool g_initialised = false;
bool g_device_set = false;
const sl::ViewportHandle kViewport{0};

// What the features asked for (copied: the kit's strings are its own).
std::vector<std::string> g_instance_extension_names, g_device_extension_names;
std::vector<const char*> g_instance_extensions, g_device_extensions;
std::vector<std::string> g_features12, g_features13;

// The device and the window's swapchain the kit made.
SsnDlssgDevice g_device{};
VkSurfaceKHR g_surface = VK_NULL_HANDLE;
VkSwapchainKHR g_swapchain = VK_NULL_HANDLE;
VkExtent2D g_window{};
uint32_t g_images = 0;

// Frames: the token of the frame being shown (the present markers use it), whether its constants
// were given, the mode set last, and the presents counted (the FPS pill).
sl::FrameToken* g_frame_token = nullptr;
uint64_t g_constants_frame = ~0ull;
sl::Constants g_last_constants{};
bool g_have_constants = false;
sl::DLSSGMode g_mode = sl::DLSSGMode::eOff;
bool g_options_set = false;
bool g_stopped = false; // the kit reported it cannot run here: frame generation stays off
std::atomic<uint64_t> g_presents{0};
std::atomic<int> g_api_error{0}; // the last Vulkan error the kit's present thread reported
void* g_window_handle = nullptr;  // the window (HWND), to tell whether it has the focus
// Counts for the five-second report (ReportState); the renderer's thread only.
struct Report {
    uint64_t since = 0;
    uint32_t presents = 0, pictures = 0, with_two = 0, with_one = 0, with_none = 0;
    uint32_t generate_frames = 0, prepared_frames = 0, mode_changes = 0;
};
Report g_report;

void Log(const char* format, ...) {
    if (g_log == nullptr) {
        return;
    }
    char line[768];
    va_list args;
    va_start(args, format);
    std::vsnprintf(line, sizeof(line), format, args);
    va_end(args);
    g_log(line);
}

int Fail(const char* format, ...) {
    char line[512];
    va_list args;
    va_start(args, format);
    std::vsnprintf(line, sizeof(line), format, args);
    va_end(args);
    g_why = line;
    Log("%s", line);
    return 0;
}

// Streamline's own log lines (warnings and errors always, the rest at its default level).
void OnStreamlineLog(sl::LogType type, const char* message) {
    if (message == nullptr) {
        return;
    }
    std::string text(message);
    while (!text.empty() && (text.back() == '\n' || text.back() == '\r')) {
        text.pop_back();
    }
    Log("Streamline (%s): %s",
        type == sl::LogType::eError ? "error" : type == sl::LogType::eWarn ? "warning" : "info", text.c_str());
}

// Called by the kit's present thread when a present or acquire of its own failed: noted only (the
// thread must not wait), logged at the next frame.
void OnApiError(const sl::APIError& error) {
    g_api_error.store(static_cast<int>(error.vkRes), std::memory_order_relaxed);
}

std::wstring BridgeFolder() {
    HMODULE self = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            reinterpret_cast<LPCWSTR>(&g_sl), &self)) {
        return {};
    }
    wchar_t path[MAX_PATH]{};
    const DWORD length = GetModuleFileNameW(self, path, MAX_PATH);
    if (length == 0 || length >= MAX_PATH) {
        return {};
    }
    std::wstring folder(path, length);
    return folder.substr(0, folder.find_last_of(L"\\/"));
}

template <typename T>
bool Export(const char* name, T** out) {
    *out = reinterpret_cast<T*>(reinterpret_cast<void*>(GetProcAddress(g_sl.module, name)));
    return *out != nullptr;
}

bool Done(sl::Result result, const char* what); // a call done, Streamline's warnings included (below)

template <typename T>
bool FeatureFunction(sl::Feature feature, const char* name, T** out) {
    void* function = nullptr;
    if (g_sl.GetFeatureFunction(feature, name, function) != sl::Result::eOk || function == nullptr) {
        return false;
    }
    *out = reinterpret_cast<T*>(function);
    return true;
}

void AddName(std::vector<std::string>* names, const char* name) {
    for (const std::string& known : *names) {
        if (known == name) {
            return;
        }
    }
    names->emplace_back(name);
}

void Pointers(const std::vector<std::string>& names, std::vector<const char*>* out) {
    out->clear();
    for (const std::string& name : names) {
        out->push_back(name.c_str());
    }
}

bool HasFlag(sl::FeatureRequirementFlags flags, sl::FeatureRequirementFlags flag) {
    return (static_cast<uint32_t>(flags) & static_cast<uint32_t>(flag)) != 0;
}

constexpr sl::Feature kFeatures[] = {sl::kFeatureDLSS_G, sl::kFeatureReflex, sl::kFeaturePCL};

const char* FeatureName(sl::Feature feature) {
    switch (feature) {
    case sl::kFeatureDLSS_G: return "DLSS Frame Generation";
    case sl::kFeatureReflex: return "Reflex";
    case sl::kFeaturePCL: return "PC Latency stats";
    default: return "a feature";
    }
}

int Init(const SsnDlssgInit* init, SsnDlssgNames* instance_extensions) {
    g_log = init->log;
    g_reflex = init->reflex;
    if (g_initialised) {
        *instance_extensions = {static_cast<uint32_t>(g_instance_extensions.size()), g_instance_extensions.data()};
        return 1;
    }
    const std::wstring folder = BridgeFolder();
    const std::wstring interposer = folder + L"\\sl.interposer.dll";
    if (folder.empty() || GetFileAttributesW(interposer.c_str()) == INVALID_FILE_ATTRIBUTES) {
        return Fail("sl.interposer.dll is not beside the program");
    }
    // NVIDIA's guide (ProgrammingGuide.md 2.1.1): load only a genuine, signed interposer.
    if (!sl::security::verifyEmbeddedSignature(interposer.c_str())) {
        return Fail("sl.interposer.dll does not carry NVIDIA's signature: it is not loaded");
    }
    g_sl.module = LoadLibraryExW(interposer.c_str(), nullptr,
                                 LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
    if (g_sl.module == nullptr) {
        return Fail("sl.interposer.dll could not be loaded (Windows error %lu)", GetLastError());
    }
    if (!Export("slInit", &g_sl.Init) || !Export("slIsFeatureSupported", &g_sl.IsFeatureSupported) ||
        !Export("slGetFeatureRequirements", &g_sl.GetFeatureRequirements) ||
        !Export("slGetFeatureFunction", &g_sl.GetFeatureFunction) || !Export("slSetVulkanInfo", &g_sl.SetVulkanInfo) ||
        !Export("slGetNewFrameToken", &g_sl.GetNewFrameToken) || !Export("slSetConstants", &g_sl.SetConstants) ||
        !Export("slSetTagForFrame", &g_sl.SetTagForFrame)) {
        return Fail("sl.interposer.dll lacks a function Streamline 2.14 has");
    }
    g_sl.GetDeviceProcAddr = reinterpret_cast<PFN_vkGetDeviceProcAddr>(
        reinterpret_cast<void*>(GetProcAddress(g_sl.module, "vkGetDeviceProcAddr")));
    g_sl.GetInstanceProcAddr = reinterpret_cast<PFN_vkGetInstanceProcAddr>(
        reinterpret_cast<void*>(GetProcAddress(g_sl.module, "vkGetInstanceProcAddr")));
    if (g_sl.GetDeviceProcAddr == nullptr || g_sl.GetInstanceProcAddr == nullptr) {
        return Fail("sl.interposer.dll lacks its Vulkan entry points");
    }
    static const wchar_t* plugin_paths[1];
    static std::wstring plugin_folder;
    plugin_folder = folder;
    plugin_paths[0] = plugin_folder.c_str();
    sl::Preferences preferences{};
    preferences.showConsole = false;
    preferences.logLevel = sl::LogLevel::eDefault;
    preferences.pathsToPlugins = plugin_paths;
    preferences.numPathsToPlugins = 1;
    preferences.pathToLogsAndData = nullptr; // its lines go to the port's log (OnStreamlineLog)
    preferences.logMessageCallback = &OnStreamlineLog;
    // Manual hooking (ProgrammingGuideManualHooking.md); no updates fetched over the net (no OTA).
    preferences.flags = sl::PreferenceFlags::eDisableCLStateTracking | sl::PreferenceFlags::eUseManualHooking |
                        sl::PreferenceFlags::eUseFrameBasedResourceTagging;
    preferences.featuresToLoad = kFeatures;
    preferences.numFeaturesToLoad = static_cast<uint32_t>(std::size(kFeatures));
    // No application id from NVIDIA: an engine type, version and project id instead (sl.h).
    preferences.engine = sl::EngineType::eCustom;
    preferences.engineVersion = "1.0";
    preferences.projectId = "5e2c9a4f-3b71-4d0e-9c6a-8f1d2b7e4a63";
    preferences.renderAPI = sl::RenderAPI::eVulkan;
    const sl::Result started = g_sl.Init(preferences, sl::kSDKVersion);
    if (started != sl::Result::eOk) {
        return Fail("Streamline did not start (slInit: result %d)", static_cast<int>(started));
    }
    for (const sl::Feature feature : kFeatures) {
        sl::FeatureRequirements needs{};
        const sl::Result asked = g_sl.GetFeatureRequirements(feature, needs);
        if (asked != sl::Result::eOk) {
            return Fail("Streamline did not load %s (result %d): its plugin or NVIDIA's runtime is missing, or the "
                        "card, driver or Windows cannot run it",
                        FeatureName(feature), static_cast<int>(asked));
        }
        if (feature == sl::kFeatureDLSS_G && !HasFlag(needs.flags, sl::FeatureRequirementFlags::eVulkanSupported)) {
            return Fail("DLSS Frame Generation reports no Vulkan support");
        }
        for (uint32_t i = 0; i < needs.vkNumInstanceExtensions; ++i) {
            AddName(&g_instance_extension_names, needs.vkInstanceExtensions[i]);
        }
        Log("%s: driver %u.%u (needs %u.%u), Windows %u.%u.%u (needs %u.%u.%u)%s", FeatureName(feature),
            needs.driverVersionDetected.major, needs.driverVersionDetected.minor, needs.driverVersionRequired.major,
            needs.driverVersionRequired.minor, needs.osVersionDetected.major, needs.osVersionDetected.minor,
            needs.osVersionDetected.build, needs.osVersionRequired.major, needs.osVersionRequired.minor,
            needs.osVersionRequired.build,
            HasFlag(needs.flags, sl::FeatureRequirementFlags::eHardwareSchedulingRequired)
                ? "; needs hardware-accelerated GPU scheduling"
                : "");
    }
    Pointers(g_instance_extension_names, &g_instance_extensions);
    g_initialised = true;
    *instance_extensions = {static_cast<uint32_t>(g_instance_extensions.size()), g_instance_extensions.data()};
    return 1;
}

int DeviceNeeds(VkPhysicalDevice physical, SsnDlssgDeviceNeeds* out) {
    *out = {};
    if (!g_initialised) {
        return Fail("Streamline did not start");
    }
    sl::AdapterInfo adapter{};
    adapter.vkPhysicalDevice = physical;
    for (const sl::Feature feature : {sl::kFeatureDLSS_G, sl::kFeatureReflex}) {
        const sl::Result supported = g_sl.IsFeatureSupported(feature, adapter);
        if (supported != sl::Result::eOk) {
            const char* hint = supported == sl::Result::eErrorOSDisabledHWS
                                   ? ": Windows' hardware-accelerated GPU scheduling is off"
                               : supported == sl::Result::eErrorDriverOutOfDate ? ": the graphics driver is too old"
                               : supported == sl::Result::eErrorOSOutOfDate     ? ": Windows is too old"
                               : supported == sl::Result::eErrorNoSupportedAdapterFound ||
                                       supported == sl::Result::eErrorAdapterNotSupported
                                   ? ": this graphics card cannot run it (DLSS Frame Generation needs a GeForce RTX 40 "
                                     "or newer)"
                                   : "";
            return Fail("%s does not run here (result %d)%s", FeatureName(feature), static_cast<int>(supported), hint);
        }
    }
    g_device_extension_names.clear();
    g_features12.clear();
    g_features13.clear();
    for (const sl::Feature feature : kFeatures) {
        sl::FeatureRequirements needs{};
        if (g_sl.GetFeatureRequirements(feature, needs) != sl::Result::eOk) {
            return Fail("Streamline gave no requirements for %s", FeatureName(feature));
        }
        for (uint32_t i = 0; i < needs.vkNumDeviceExtensions; ++i) {
            AddName(&g_device_extension_names, needs.vkDeviceExtensions[i]);
        }
        for (uint32_t i = 0; i < needs.vkNumFeatures12; ++i) {
            AddName(&g_features12, needs.vkFeatures12[i]);
        }
        for (uint32_t i = 0; i < needs.vkNumFeatures13; ++i) {
            AddName(&g_features13, needs.vkFeatures13[i]);
        }
        out->graphics_queues += needs.vkNumGraphicsQueuesRequired;
        out->compute_queues += needs.vkNumComputeQueuesRequired;
        if (needs.vkNumOpticalFlowQueuesRequired != 0) {
            // Not given: without its own queue the kit runs optical flow "in interop mode"
            // (ProgrammingGuideManualHooking.md 5.2.1).
            Log("%s asks for %u optical flow queue(s); not given: it runs optical flow in interop mode",
                FeatureName(feature), needs.vkNumOpticalFlowQueuesRequired);
        }
    }
    Pointers(g_device_extension_names, &g_device_extensions);
    out->device_extensions = {static_cast<uint32_t>(g_device_extensions.size()), g_device_extensions.data()};
    return 1;
}

// The Vulkan 1.2 and 1.3 feature structures are sType, pNext and then only VkBool32 fields: those
// the kit names are switched on in the port's, when the card offers them.
template <typename Features>
bool Merge(const Features& wanted, Features* features, const Features& offered, size_t first, const char* which) {
    const size_t count = (sizeof(Features) - first) / sizeof(VkBool32);
    const auto* want = reinterpret_cast<const VkBool32*>(reinterpret_cast<const char*>(&wanted) + first);
    const auto* have = reinterpret_cast<const VkBool32*>(reinterpret_cast<const char*>(&offered) + first);
    auto* set = reinterpret_cast<VkBool32*>(reinterpret_cast<char*>(features) + first);
    for (size_t i = 0; i < count; ++i) {
        if (want[i] == VK_TRUE) {
            if (have[i] != VK_TRUE) {
                Fail("the graphics card does not offer a Vulkan %s feature DLSS Frame Generation needs (field %zu)",
                     which, i);
                return false;
            }
            set[i] = VK_TRUE;
        }
    }
    return true;
}

int AddFeatures(VkPhysicalDeviceVulkan12Features* features12, const VkPhysicalDeviceVulkan12Features* offered12,
                VkPhysicalDeviceVulkan13Features* features13, const VkPhysicalDeviceVulkan13Features* offered13) {
    std::vector<const char*> names12, names13;
    Pointers(g_features12, &names12);
    Pointers(g_features13, &names13);
    const VkPhysicalDeviceVulkan12Features wanted12 =
        sl::getVkPhysicalDeviceVulkan12Features(static_cast<uint32_t>(names12.size()), names12.data());
    const VkPhysicalDeviceVulkan13Features wanted13 =
        sl::getVkPhysicalDeviceVulkan13Features(static_cast<uint32_t>(names13.size()), names13.data());
    // Checked first, both, so that nothing is switched on when one is missing.
    VkPhysicalDeviceVulkan12Features scratch12 = *features12;
    VkPhysicalDeviceVulkan13Features scratch13 = *features13;
    if (!Merge(wanted12, &scratch12, *offered12, offsetof(VkPhysicalDeviceVulkan12Features, samplerMirrorClampToEdge),
               "1.2") ||
        !Merge(wanted13, &scratch13, *offered13, offsetof(VkPhysicalDeviceVulkan13Features, robustImageAccess), "1.3")) {
        return 0;
    }
    Merge(wanted12, features12, *offered12, offsetof(VkPhysicalDeviceVulkan12Features, samplerMirrorClampToEdge), "1.2");
    Merge(wanted13, features13, *offered13, offsetof(VkPhysicalDeviceVulkan13Features, robustImageAccess), "1.3");
    return 1;
}

int SetDevice(const SsnDlssgDevice* device) {
    if (!g_initialised) {
        return Fail("Streamline did not start");
    }
    g_device = *device;
    sl::VulkanInfo info{};
    info.instance = device->instance;
    info.physicalDevice = device->physical;
    info.device = device->device;
    info.graphicsQueueFamily = device->graphics_family;
    info.graphicsQueueIndex = device->graphics_first;
    info.computeQueueFamily = device->compute_family;
    info.computeQueueIndex = device->compute_first;
    info.useNativeOpticalFlowMode = false;
    const sl::Result told = g_sl.SetVulkanInfo(info);
    if (told != sl::Result::eOk) {
        return Fail("Streamline did not take the device (slSetVulkanInfo: result %d)", static_cast<int>(told));
    }
    const auto device_proc = [&](const char* name) {
        return g_sl.GetDeviceProcAddr(device->device, name);
    };
    const auto instance_proc = [&](const char* name) {
        return g_sl.GetInstanceProcAddr(device->instance, name);
    };
    g_sl.CreateSwapchain = reinterpret_cast<PFN_vkCreateSwapchainKHR>(device_proc("vkCreateSwapchainKHR"));
    g_sl.DestroySwapchain = reinterpret_cast<PFN_vkDestroySwapchainKHR>(device_proc("vkDestroySwapchainKHR"));
    g_sl.GetSwapchainImages = reinterpret_cast<PFN_vkGetSwapchainImagesKHR>(device_proc("vkGetSwapchainImagesKHR"));
    g_sl.AcquireNextImage = reinterpret_cast<PFN_vkAcquireNextImageKHR>(device_proc("vkAcquireNextImageKHR"));
    g_sl.QueuePresent = reinterpret_cast<PFN_vkQueuePresentKHR>(device_proc("vkQueuePresentKHR"));
    g_sl.DeviceWaitIdle = reinterpret_cast<PFN_vkDeviceWaitIdle>(device_proc("vkDeviceWaitIdle"));
    g_sl.CreateWin32Surface = reinterpret_cast<PFN_vkCreateWin32SurfaceKHR>(instance_proc("vkCreateWin32SurfaceKHR"));
    g_sl.DestroySurface = reinterpret_cast<PFN_vkDestroySurfaceKHR>(instance_proc("vkDestroySurfaceKHR"));
    if (g_sl.CreateSwapchain == nullptr || g_sl.DestroySwapchain == nullptr || g_sl.GetSwapchainImages == nullptr ||
        g_sl.AcquireNextImage == nullptr || g_sl.QueuePresent == nullptr || g_sl.DeviceWaitIdle == nullptr ||
        g_sl.CreateWin32Surface == nullptr || g_sl.DestroySurface == nullptr) {
        return Fail("Streamline gave no stand-in for a swapchain call");
    }
    if (!FeatureFunction(sl::kFeatureDLSS_G, "slDLSSGSetOptions", &g_sl.DLSSGSetOptions) ||
        !FeatureFunction(sl::kFeatureDLSS_G, "slDLSSGGetState", &g_sl.DLSSGGetState) ||
        !FeatureFunction(sl::kFeatureReflex, "slReflexSetOptions", &g_sl.ReflexSetOptions) ||
        !FeatureFunction(sl::kFeatureReflex, "slReflexSleep", &g_sl.ReflexSleep) ||
        !FeatureFunction(sl::kFeaturePCL, "slPCLSetMarker", &g_sl.PCLSetMarker)) {
        return Fail("Streamline's DLSS Frame Generation, Reflex or PC Latency plugin did not start on the device");
    }
    // Reflex is mandatory for DLSS Frame Generation (ProgrammingGuideDLSS_G.md 8.0), and its low
    // latency mode must be on: with it off the kit stops at its first generated picture
    // ("eDLSSGStatusFailReflexNotDetectedAtRuntime - sl.reflex must be enabled and active", card test
    // of 05/12/2026). On, or on with boost when asked; set once.
    sl::ReflexOptions reflex{};
    reflex.mode = g_reflex == 2 ? sl::ReflexMode::eLowLatencyWithBoost : sl::ReflexMode::eLowLatency;
    const sl::Result reflex_set = g_sl.ReflexSetOptions(reflex);
    if (reflex_set != sl::Result::eOk) {
        return Fail("Reflex did not take its options (result %d)", static_cast<int>(reflex_set));
    }
    g_device_set = true;
    Log("Streamline is on the device: DLSS Frame Generation can start (Reflex %s; the kit's graphics queues from %u "
        "of family %u, compute queues from %u of family %u)",
        g_reflex == 2 ? "on with boost" : "on", device->graphics_first,
        device->graphics_family, device->compute_first, device->compute_family);
    return 1;
}

const char* Why() {
    return g_why.c_str();
}

// --- Frame generation ---------------------------------------------------------------------------

sl::FrameToken* Token(uint64_t frame_id) {
    sl::FrameToken* token = nullptr;
    const uint32_t index = static_cast<uint32_t>(frame_id);
    if (!Done(g_sl.GetNewFrameToken(token, &index), "a new frame")) {
        return nullptr;
    }
    return token;
}

void Marker(sl::PCLMarker marker, sl::FrameToken* token) {
    if (token != nullptr) {
        g_sl.PCLSetMarker(marker, *token);
    }
}

// Streamline adds a warning to a call that worked when the card's memory budget is used up
// (sl::Result::eWarnOutOfVRAM, "not stomping the error", sl.common): the call was done. The owner's
// session of 05/12/2026 lost frame generation for good at a cut-scene because SetOptions answered this
// warning every frame and the bridge took it for a refusal. Said once in the log.
bool Done(sl::Result result, const char* what) {
    if (result == sl::Result::eOk) {
        return true;
    }
    if (result == sl::Result::eWarnOutOfVRAM) {
        static bool said = false;
        if (!said) {
            said = true;
            Log("Streamline warns that the card's memory budget is used up (at %s): it goes on, with possible stutter",
                what);
        }
        return true;
    }
    return false;
}

bool SetMode(sl::DLSSGMode mode) {
    if (g_options_set && mode == g_mode) {
        return true;
    }
    sl::DLSSGOptions options{};
    options.mode = mode;
    options.numFramesToGenerate = 1;
    // Off between scenes without freeing its memory (no stutter when it comes back on, 6.4).
    options.flags = sl::DLSSGFlags::eRetainResourcesWhenOff;
    options.numBackBuffers = g_images;
    options.onErrorCallback = &OnApiError;
    const sl::Result set = g_sl.DLSSGSetOptions(kViewport, options);
    if (!Done(set, "the options")) {
        Log("DLSS Frame Generation did not take its options (result %d)", static_cast<int>(set));
        return false;
    }
    g_mode = mode;
    g_options_set = true;
    ++g_report.mode_changes;
    return true;
}

// What the kit did, logged every five seconds while it runs (the pill alone cannot tell a picture
// it made from one it was given; and the kit makes none while the window does not have the focus:
// "DLSS-G disabled: window not focused", its log at info level).
void ReportState(const sl::DLSSGState& state) {
    Report& r = g_report;
    const uint64_t now = GetTickCount64();
    if (r.since == 0) {
        r.since = now;
    }
    if (now - r.since < 5000) {
        return;
    }
    const bool focused = g_window_handle != nullptr && GetForegroundWindow() == static_cast<HWND>(g_window_handle);
    Log("DLSS Frame Generation, last %.1f s: %u presents, %u pictures counted by the kit (%u presents with 2 or "
        "more, %u with 1, %u with 0); %u frames asked to generate, %u frames with depth and motion, %u mode changes; "
        "status 0x%x, up to %u generated a frame, vsync %s; the window %s the focus",
        (now - r.since) / 1000.0, r.presents, r.pictures, r.with_two, r.with_one, r.with_none, r.generate_frames,
        r.prepared_frames, r.mode_changes, static_cast<unsigned>(state.status), state.numFramesToGenerateMax,
        state.bIsVsyncSupportAvailable == sl::Boolean::eTrue ? "available" : "not available",
        focused ? "has" : "does NOT have (the kit makes no pictures then)");
    r = {};
    r.since = now;
}

void Describe(SsnFsrSwapchain* out) {
    out->swapchain = g_swapchain;
    out->get_images = g_sl.GetSwapchainImages;
    out->acquire = g_sl.AcquireNextImage;
    out->present = nullptr; // set by the caller (Present, below)
    out->surface = g_surface;
}

VKAPI_ATTR VkResult VKAPI_CALL Present(VkQueue queue, const VkPresentInfoKHR* info) {
    sl::FrameToken* token = g_frame_token;
    Marker(sl::PCLMarker::ePresentStart, token);
    const VkResult result = g_sl.QueuePresent(queue, info);
    Marker(sl::PCLMarker::ePresentEnd, token);
    // The pictures presented for this frame (2 with a generated one), for the FPS pill (13.0).
    sl::DLSSGState state{};
    if (Done(g_sl.DLSSGGetState(kViewport, state, nullptr), "its state")) {
        g_presents.fetch_add(state.numFramesActuallyPresented != 0 ? state.numFramesActuallyPresented : 1,
                             std::memory_order_relaxed);
        Report& r = g_report;
        ++r.presents;
        r.pictures += state.numFramesActuallyPresented;
        ++(state.numFramesActuallyPresented >= 2 ? r.with_two : state.numFramesActuallyPresented == 1 ? r.with_one
                                                                                                     : r.with_none);
        ReportState(state);
        if (state.status != sl::DLSSGStatus::eOk && g_mode != sl::DLSSGMode::eOff && !g_stopped) {
            g_stopped = true;
            Log("DLSS Frame Generation reports it cannot run (status 0x%x: 1 picture too small, 2 Reflex not seen, "
                "4 HDR format, 8 camera constants invalid); it stays off for the rest of the run",
                static_cast<unsigned>(state.status));
            SetMode(sl::DLSSGMode::eOff);
        }
    } else {
        g_presents.fetch_add(1, std::memory_order_relaxed);
    }
    return result;
}

int MakeSwapchain(const VkSwapchainCreateInfoKHR& wanted, SsnFsrSwapchain* out) {
    VkSwapchainCreateInfoKHR info = wanted;
    info.surface = g_surface;
    info.oldSwapchain = VK_NULL_HANDLE;
    g_images = info.minImageCount;
    // The options are set by the frames (FgFrame), once a frame at most: setting them here too made
    // the kit warn of a "repeated slDLSSGSetOptions() call" for the first frame.
    VkSwapchainKHR swapchain = VK_NULL_HANDLE;
    const VkResult made = g_sl.CreateSwapchain(g_device.device, &info, nullptr, &swapchain);
    if (made != VK_SUCCESS || swapchain == VK_NULL_HANDLE) {
        return Fail("Streamline did not make the window's swapchain (Vulkan result %d)", static_cast<int>(made));
    }
    g_swapchain = swapchain;
    g_window = info.imageExtent;
    Describe(out);
    out->present = &Present;
    return 1;
}

int FgStart(const SsnFsrFgStart* start, SsnFsrSwapchain* out) {
    if (!g_device_set || g_swapchain != VK_NULL_HANDLE) {
        return 0;
    }
    if (start->log != nullptr) {
        g_log = start->log;
    }
    g_window_handle = start->window;
    // The kit finds the window from the surface it saw made (sl.interposer's vkCreateWin32SurfaceKHR
    // notes which window a surface is for): a surface of its own for the port's window.
    if (g_surface == VK_NULL_HANDLE) {
        VkWin32SurfaceCreateInfoKHR surface{VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR};
        surface.hinstance = GetModuleHandleW(nullptr);
        surface.hwnd = static_cast<HWND>(start->window);
        const VkResult made = g_sl.CreateWin32Surface(start->instance, &surface, nullptr, &g_surface);
        if (made != VK_SUCCESS) {
            g_surface = VK_NULL_HANDLE;
            return Fail("Streamline did not make a surface for the window (Vulkan result %d)", static_cast<int>(made));
        }
    }
    return MakeSwapchain(start->create_info, out);
}

void FgWait() {
    if (g_device_set) {
        g_sl.DeviceWaitIdle(g_device.device); // the kit's stand-in: its present thread finishes too
    }
}

int FgResize(const VkSwapchainCreateInfoKHR* info, SsnFsrSwapchain* out) {
    if (g_surface == VK_NULL_HANDLE) {
        return 0;
    }
    // Off before the window's swapchain changes (17.0); on again with the next frame that has a scene.
    SetMode(sl::DLSSGMode::eOff);
    if (g_swapchain != VK_NULL_HANDLE) {
        g_sl.DestroySwapchain(g_device.device, g_swapchain, nullptr);
        g_swapchain = VK_NULL_HANDLE;
    }
    return MakeSwapchain(*info, out);
}

sl::Resource Image(VkImage image, VkImageView view, VkFormat format, uint32_t width, uint32_t height,
                   uint32_t levels, VkImageUsageFlags usage, VkImageLayout layout) {
    sl::Resource resource(sl::ResourceType::eTex2d, image, nullptr, view, static_cast<uint32_t>(layout));
    resource.width = width;
    resource.height = height;
    resource.nativeFormat = static_cast<uint32_t>(format);
    resource.mipLevels = levels;
    resource.arrayLayers = 1;
    resource.flags = 0;
    resource.usage = usage;
    return resource;
}

sl::float4x4 Matrix(const float rows[4][4]) {
    sl::float4x4 matrix;
    for (uint32_t i = 0; i < 4; ++i) {
        matrix.setRow(i, sl::float4(rows[i][0], rows[i][1], rows[i][2], rows[i][3]));
    }
    return matrix;
}

// The frame's camera constants (ProgrammingGuide.md 2.11.1). The port knows the game's near and far
// planes and vertical field of view, not its view matrix: the projection is built from those (row
// vectors, +z ahead, depth 1 at the near plane and 0 at the far one, as the game's depth), and the
// camera's own motion is left to the motion vectors, which include it (clipToPrevClip identity).
sl::Constants Constants(const SsnFsrFgPrepare& p) {
    const float aspect = p.render_height != 0 ? static_cast<float>(p.render_width) / p.render_height : 16.0f / 9.0f;
    const float y_scale = 1.0f / std::tan(p.vertical_fov * 0.5f);
    const float x_scale = y_scale / aspect;
    const float n = p.near_plane, f = p.far_plane;
    const float a = n / (n - f), b = n * f / (f - n); // depth = a + b / z
    const float view_to_clip[4][4] = {{x_scale, 0, 0, 0}, {0, y_scale, 0, 0}, {0, 0, a, 1}, {0, 0, b, 0}};
    const float clip_to_view[4][4] = {
        {1 / x_scale, 0, 0, 0}, {0, 1 / y_scale, 0, 0}, {0, 0, 0, 1 / b}, {0, 0, 1, -a / b}};
    const float identity[4][4] = {{1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, 0}, {0, 0, 0, 1}};
    sl::Constants c{};
    c.cameraViewToClip = Matrix(view_to_clip);
    c.clipToCameraView = Matrix(clip_to_view);
    c.clipToLensClip = Matrix(identity);
    c.clipToPrevClip = Matrix(identity);
    c.prevClipToClip = Matrix(identity);
    c.jitterOffset = sl::float2(p.jitter_x, p.jitter_y);
    // The stored motion times motion_scale is in render pixels (current to previous); the kit wants it
    // in [-1, 1] of the picture.
    c.mvecScale = sl::float2(p.render_width != 0 ? p.motion_scale_x / p.render_width : 0.0f,
                             p.render_height != 0 ? p.motion_scale_y / p.render_height : 0.0f);
    c.cameraPinholeOffset = sl::float2(0.0f, 0.0f);
    c.cameraPos = sl::float3(0.0f, 0.0f, 0.0f);
    c.cameraUp = sl::float3(0.0f, 1.0f, 0.0f);
    c.cameraRight = sl::float3(1.0f, 0.0f, 0.0f);
    c.cameraFwd = sl::float3(0.0f, 0.0f, 1.0f);
    c.cameraNear = n;
    c.cameraFar = f;
    c.cameraFOV = p.vertical_fov;
    c.cameraAspectRatio = aspect;
    c.depthInverted = sl::Boolean::eTrue; // the game's depth: the sky is 0
    c.cameraMotionIncluded = sl::Boolean::eTrue;
    c.motionVectors3D = sl::Boolean::eFalse;
    c.reset = p.reset != 0 ? sl::Boolean::eTrue : sl::Boolean::eFalse;
    c.orthographicProjection = sl::Boolean::eFalse;
    c.motionVectorsDilated = sl::Boolean::eFalse;
    c.motionVectorsJittered = p.motion_jittered != 0 ? sl::Boolean::eTrue : sl::Boolean::eFalse;
    return c;
}

int FgPrepare(const SsnFsrFgPrepare* p) {
    if (g_swapchain == VK_NULL_HANDLE || g_stopped) {
        return 0;
    }
    sl::FrameToken* token = Token(p->frame_id);
    if (token == nullptr) {
        return 0;
    }
    // The port has no simulation of its own to mark: the game's frame is ready when the renderer
    // reaches it, so the sleep and the simulation markers come here, one frame each.
    g_sl.ReflexSleep(*token);
    Marker(sl::PCLMarker::eSimulationStart, token);
    Marker(sl::PCLMarker::eSimulationEnd, token);
    Marker(sl::PCLMarker::eRenderSubmitStart, token);
    const sl::Constants constants = Constants(*p);
    if (!Done(g_sl.SetConstants(constants, *token, kViewport), "the constants")) {
        return 0;
    }
    g_last_constants = constants;
    g_have_constants = true;
    g_constants_frame = p->frame_id;
    // Depth and motion are the upscaler's own inputs, used again by the next frame: the kit copies
    // them now, on the frame's commands (eOnlyValidNow), in the layout they are in here.
    sl::Resource depth = Image(p->depth.image, p->depth_view, p->depth.format, p->depth.width, p->depth.height,
                               p->depth.levels, p->depth_usage, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    sl::Resource motion = Image(p->motion.image, p->motion_view, p->motion.format, p->motion.width, p->motion.height,
                                p->motion.levels, p->motion_usage, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    const sl::Extent render{0, 0, p->render_width, p->render_height};
    const sl::ResourceTag tags[] = {
        sl::ResourceTag(&depth, sl::kBufferTypeDepth, sl::ResourceLifecycle::eOnlyValidNow, &render),
        sl::ResourceTag(&motion, sl::kBufferTypeMotionVectors, sl::ResourceLifecycle::eOnlyValidNow, &render),
    };
    sl::CommandBuffer* commands = reinterpret_cast<sl::CommandBuffer*>(p->commands);
    const sl::Result tagged = g_sl.SetTagForFrame(*token, kViewport, tags, static_cast<uint32_t>(std::size(tags)),
                                                  commands);
    if (!Done(tagged, "the tags")) {
        Log("DLSS Frame Generation did not take the frame's depth and motion (result %d)", static_cast<int>(tagged));
        return 0;
    }
    ++g_report.prepared_frames;
    return 1;
}

int FgFrame(const SsnFsrFgFrame* frame) {
    if (g_swapchain == VK_NULL_HANDLE) {
        return 0;
    }
    if (const int error = g_api_error.exchange(0, std::memory_order_relaxed); error != 0) {
        Log("DLSS Frame Generation's present thread had a Vulkan error %d", error);
    }
    sl::FrameToken* token = Token(frame->frame_id);
    g_frame_token = token;
    if (token == nullptr) {
        return 0;
    }
    const bool prepared = g_constants_frame == frame->frame_id;
    if (!prepared) {
        // A frame without a scene (a menu, a film): the markers and the constants are still given
        // (the kit matches every present to a frame), with "reset", and no picture is made.
        g_sl.ReflexSleep(*token);
        Marker(sl::PCLMarker::eSimulationStart, token);
        Marker(sl::PCLMarker::eSimulationEnd, token);
        Marker(sl::PCLMarker::eRenderSubmitStart, token);
        if (g_have_constants) {
            sl::Constants constants = g_last_constants;
            constants.reset = sl::Boolean::eTrue;
            g_sl.SetConstants(constants, *token, kViewport);
        }
    }
    Marker(sl::PCLMarker::eRenderSubmitEnd, token);
    const bool generate = frame->generate != 0 && prepared && !g_stopped;
    g_report.generate_frames += generate ? 1 : 0;
    if (!SetMode(generate ? sl::DLSSGMode::eOn : sl::DLSSGMode::eOff) || !generate) {
        return 0;
    }
    // The HUD-less picture stays as it is until this frame is presented (the renderer keeps two in
    // turns); the window's image is a stand-in of the kit's, so only where the game's picture is in it
    // is tagged (the "backbuffer" subrect, 5.2).
    std::vector<sl::ResourceTag> tags;
    sl::Resource hudless{};
    const sl::Extent window{0, 0, g_window.width, g_window.height};
    if (frame->hudless.image != VK_NULL_HANDLE) {
        hudless = Image(frame->hudless.image, frame->hudless_view, frame->hudless.format, frame->hudless.width,
                        frame->hudless.height, frame->hudless.levels, frame->hudless_usage,
                        VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        tags.emplace_back(&hudless, sl::kBufferTypeHUDLessColor, sl::ResourceLifecycle::eValidUntilPresent, &window);
    }
    const sl::Extent rect{static_cast<uint32_t>(frame->rect_y), static_cast<uint32_t>(frame->rect_x),
                          static_cast<uint32_t>(frame->rect_width), static_cast<uint32_t>(frame->rect_height)};
    // Always given (the whole window when the picture fills it): without it the kit warned of an
    // "invalid backbuffer resource extent (0 x 0)".
    tags.emplace_back(nullptr, sl::kBufferTypeBackbuffer, sl::ResourceLifecycle::eValidUntilPresent,
                      rect ? &rect : &window);
    if (!tags.empty() && !Done(g_sl.SetTagForFrame(*token, kViewport, tags.data(), static_cast<uint32_t>(tags.size()),
                                                   nullptr), "the frame's HUD-less picture")) {
        Log("DLSS Frame Generation did not take the frame's HUD-less picture or where it is in the window");
    }
    return 1;
}

uint64_t FgPresents() {
    return g_presents.load(std::memory_order_relaxed);
}

const SsnFsrFgApi kFrameGeneration = {SSN_FSR_FG_INTERFACE_VERSION, &FgStart, &FgWait, &FgResize,
                                      &FgPrepare, &FgFrame, &FgPresents};

const SsnDlssgApi kApi = {SSN_DLSSG_INTERFACE_VERSION, &Init, &DeviceNeeds, &AddFeatures, &SetDevice, &Why,
                          &kFrameGeneration};

} // namespace

extern "C" __declspec(dllexport) const SsnDlssgApi* SsnDlssgGetApi(uint32_t version) {
    return version == SSN_DLSSG_INTERFACE_VERSION ? &kApi : nullptr;
}
