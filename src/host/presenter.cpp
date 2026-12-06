// SPDX-License-Identifier: GPL-3.0-or-later
#include "host/presenter.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <vector>

#include "base/log.h"
#include "core/runtime.h"
#include "gpu/present_blit.h"
#include "gpu/timing_limits.h"
#include "host/dlss.h"
#include "host/dlssg.h"
#include "host/notice.h"
#include "host/upscaler.h"
#include "host/progress_window.h"
#include "host/vk.h"
#include "host/window.h"
#include "libs/videoout.h"

namespace Host::Presenter {
namespace {

constexpr const char* kLog = "presenter";
constexpr u32 kWindowWidth = kPictureWidth;
constexpr u32 kWindowHeight = kPictureHeight;
// Pictures after which a swapchain replaced by a new size is destroyed: the renderer keeps at most
// one frame on its way to the card, the presenter none.
constexpr u32 kRetiredPictures = 4;

// A swapchain replaced (the window changed size), waiting for the card to be done with its images.
struct Retired {
    VkSwapchainKHR swapchain = VK_NULL_HANDLE;
    std::vector<VkImageView> views;
    std::vector<VkSemaphore> rendered;
    u32 pictures_left = kRetiredPictures;
};

struct Context {
    Window::Info window;
    VkInstance instance = VK_NULL_HANDLE;
    VkSurfaceKHR surface = VK_NULL_HANDLE;
    VkPhysicalDevice physical = VK_NULL_HANDLE;
    u32 queue_family = 0;
    VkDevice device = VK_NULL_HANDLE;
    VkQueue queue = VK_NULL_HANDLE;
    VkSwapchainKHR swapchain = VK_NULL_HANDLE;
    VkFormat format = VK_FORMAT_UNDEFINED;
    VkExtent2D extent{};
    std::vector<VkImage> images;
    std::vector<VkImageView> views;
    // The swapchain's settings as first chosen (format, mode, count): a new size keeps them.
    VkSwapchainCreateInfoKHR swapchain_info{VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR};
    std::vector<Retired> retired;
    bool out_of_date = false; // the surface refused the swapchain: a new one before the next picture
    bool suboptimal = false;  // it still works but may not fit: looked at before the next picture
    // The progress screen (ProgressWindow), drawn on the CPU at the window's size.
    VkBuffer progress_buffer = VK_NULL_HANDLE;
    VkDeviceMemory progress_memory = VK_NULL_HANDLE;
    u32* progress_pixels = nullptr;
    VkExtent2D progress_extent{};
    bool progress_logged = false;
    VkCommandPool pool = VK_NULL_HANDLE;
    VkCommandBuffer commands = VK_NULL_HANDLE;
    VkSemaphore image_acquired = VK_NULL_HANDLE;
    // The same for AcquireTarget, taken in turns: the renderer may hand a picture's commands to the
    // card without waiting for them, and a semaphore must not be used again before the card has
    // got to the commands that wait on it (at most one frame is on its way).
    VkSemaphore acquired_ring[4] = {};
    u32 acquired_next = 0;
    // One per window image: the screen may still be waiting on the one of the picture before.
    std::vector<VkSemaphore> rendered;
    VkFence frame_done = VK_NULL_HANDLE;
    // A picture made on the CPU, waiting in memory the graphics card can copy from.
    VkBuffer picture_buffer = VK_NULL_HANDLE;
    u32* picture_pixels = nullptr;
    SRWLOCK picture_lock = SRWLOCK_INIT;
    bool have_picture = false;
    bool started = false;
    bool fsr_separate_depth_stencil = false;
    Graphics graphics;
    VkDebugUtilsMessengerEXT messenger = VK_NULL_HANDLE;
    // Held while a thread uses the queue or the swapchain.
    SRWLOCK queue_lock = SRWLOCK_INIT;
    std::atomic<bool> taken_over{false};
    std::atomic<u64> test_pictures{0}; // test-screen pictures presented (TakeOver's log line)
    Gpu::Timing::PresentSkips targets_skipped; // AcquireTarget found no free image
    SRWLOCK status_lock = SRWLOCK_INIT;
    wchar_t status[96] = {};
    // The settings of the swapchain made last (MakeSwapchain), with its size.
    VkSwapchainCreateInfoKHR made_info{VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR};
    // frame_generation=fsr (docs/dlss.md "Frame generation"): AMD's kit makes the window's swapchain
    // and presents, between two of the game's pictures, one it makes itself. It starts at the first
    // AcquireTarget for which the renderer let the card finish (`idle`), and a new window size is
    // made at such a moment too. Touched only by whoever presents (the renderer, once it took over).
    bool fg_wanted = false;   // the setting is on
    bool fg_on = false;       // the kit's swapchain is the window's now (fg_calls)
    bool fg_failed = false;   // it could not start: the window works as without it for the rest of the run
    bool fg_resize = false;   // the window has a new size: the kit's swapchain is made again at the next idle moment
    bool fg_resize_logged = false;
    // Queues of the family for the kit's own threads (async compute, present, image acquire): three
    // more when the family has them, else none (the kit refuses one shared by the three).
    VkQueue fg_queues[3] = {};
    SsnFsrSwapchain fg_calls{};
};

// Who presents now owns the swapchain: the presenter's thread until TakeOver and while the
// progress screen shows (StopProgress waits for it), the renderer's from then on. The fields above
// that describe the swapchain are only touched by that thread.

std::atomic<u32> g_validation_messages{0};
std::atomic<u32> g_game_fps{0}; // the game's frames a second, as in the window's title
std::atomic<u32> g_shown_fps{0}; // frame generation: the pictures shown a second, the kit's own ones included

Context g_context;

bool Fail(std::string* error, const char* what, VkResult result) {
    if (error != nullptr) {
        *error = std::string(what) + ": " + Vk::ResultName(result);
    }
    return false;
}

// What Vulkan's validation layer has to say about our use of the API.
VKAPI_ATTR VkBool32 VKAPI_CALL OnValidationMessage(VkDebugUtilsMessageSeverityFlagBitsEXT severity,
                                                   VkDebugUtilsMessageTypeFlagsEXT,
                                                   const VkDebugUtilsMessengerCallbackDataEXT* data,
                                                   void*) {
    const u32 seen = g_validation_messages.fetch_add(1, std::memory_order_relaxed);
    if (seen < 60 && data != nullptr && data->pMessage != nullptr) {
        if ((severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT) != 0) {
            LOG_ERROR("vk.validation", "%s", data->pMessage);
        } else {
            LOG_WARN("vk.validation", "%s", data->pMessage);
        }
    } else if (seen == 60) {
        LOG_WARN("vk.validation", "more messages follow; they are only counted from here on");
    }
    return VK_FALSE;
}

void ReportValidation() {
    if (Config::Get().vk_validation) {
        LOG_INFO("vk.validation", "validation layer: %u message(s) in this run",
                 g_validation_messages.load());
    }
}
const int g_validation_report = (Runtime::AddShutdownReport(&ReportValidation), 0);

// True when the validation layer can be loaded. With the SDK's folder in the settings the layer
// is found there; otherwise it has to be installed in the system.
bool ValidationLayerPresent() {
    const std::wstring& sdk = Config::Get().vulkan_sdk_dir;
    if (!sdk.empty()) {
        SetEnvironmentVariableW(L"VK_ADD_LAYER_PATH", (sdk + L"\\Bin").c_str());
    }
    u32 count = 0;
    Vk::vkEnumerateInstanceLayerProperties(&count, nullptr);
    std::vector<VkLayerProperties> layers(count);
    Vk::vkEnumerateInstanceLayerProperties(&count, layers.data());
    for (const VkLayerProperties& layer : layers) {
        if (std::strcmp(layer.layerName, "VK_LAYER_KHRONOS_validation") == 0) {
            return true;
        }
    }
    return false;
}

bool CreateInstance(Context& c, std::string* error) {
    if (!Vk::LoadGlobal(error)) {
        return false;
    }
    u32 version = 0;
    Vk::vkEnumerateInstanceVersion(&version);
    if (version < VK_API_VERSION_1_3) {
        if (error != nullptr) {
            *error = "the graphics driver offers Vulkan " +
                     std::to_string(VK_API_VERSION_MAJOR(version)) + "." +
                     std::to_string(VK_API_VERSION_MINOR(version)) + "; 1.3 is needed";
        }
        return false;
    }
    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.pApplicationName = "Second Son Native";
    app.apiVersion = VK_API_VERSION_1_3;
    std::vector<const char*> extensions = {VK_KHR_SURFACE_EXTENSION_NAME,
                                           VK_KHR_WIN32_SURFACE_EXTENSION_NAME};
    const char* layers[] = {"VK_LAYER_KHRONOS_validation"};
    bool validate = Config::Get().vk_validation;
    if (validate && !ValidationLayerPresent()) {
        LOG_WARN("vk.validation", "the validation layer was not found (vulkan_sdk_dir in the "
                                  "settings says where the SDK is); the run goes on without it");
        validate = false;
    }
    Host::Dlss::AddInstanceExtensions(&extensions); // when the setting dlss is on
    // frame_generation=dlss: NVIDIA's Streamline starts here, before the instance (its guide asks it).
    Host::Dlssg::AddInstanceExtensions(&extensions);
    VkInstanceCreateInfo info{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    info.pApplicationInfo = &app;
    // vk_sync_validation: the layer's synchronisation checks too (the second card queue's hazards).
    const VkValidationFeatureEnableEXT sync_check[] = {VK_VALIDATION_FEATURE_ENABLE_SYNCHRONIZATION_VALIDATION_EXT};
    VkValidationFeaturesEXT features{VK_STRUCTURE_TYPE_VALIDATION_FEATURES_EXT};
    features.enabledValidationFeatureCount = 1;
    features.pEnabledValidationFeatures = sync_check;
    if (validate) {
        extensions.push_back(VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
        info.enabledLayerCount = 1;
        info.ppEnabledLayerNames = layers;
        if (Config::Get().vk_sync_validation) {
            extensions.push_back(VK_EXT_VALIDATION_FEATURES_EXTENSION_NAME);
            info.pNext = &features;
            // The layer reports each kind of message 10 times, then hides it: every hazard is wanted
            // here (the Julgador, 06/12/2026: "9 left" was "at least 10").
            SetEnvironmentVariableW(L"VK_KHRONOS_VALIDATION_DUPLICATE_MESSAGE_LIMIT", L"100000");
        }
    }
    info.enabledExtensionCount = static_cast<u32>(extensions.size());
    info.ppEnabledExtensionNames = extensions.data();
    const VkResult result = Vk::vkCreateInstance(&info, nullptr, &c.instance);
    if (result != VK_SUCCESS) {
        return Fail(error, "vkCreateInstance", result);
    }
    if (!Vk::LoadInstance(c.instance, error)) {
        return false;
    }
    if (validate && Vk::vkCreateDebugUtilsMessengerEXT != nullptr) {
        VkDebugUtilsMessengerCreateInfoEXT messenger{
            VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT};
        messenger.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT |
                                    VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
        messenger.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT |
                                VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT;
        messenger.pfnUserCallback = &OnValidationMessage;
        Vk::vkCreateDebugUtilsMessengerEXT(c.instance, &messenger, nullptr, &c.messenger);
        LOG_INFO("vk.validation", "validation layer on");
    }
    return true;
}

bool CreateSurface(Context& c, std::string* error) {
    VkWin32SurfaceCreateInfoKHR info{VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR};
    info.hinstance = static_cast<HINSTANCE>(c.window.hinstance);
    info.hwnd = static_cast<HWND>(c.window.hwnd);
    const VkResult result = Vk::vkCreateWin32SurfaceKHR(c.instance, &info, nullptr, &c.surface);
    return result == VK_SUCCESS ? true : Fail(error, "vkCreateWin32SurfaceKHR", result);
}

// The setting's text in UTF-8 (as Vulkan gives the card's name), with A-Z made a-z when asked.
std::string Utf8(const std::wstring& text, bool lower) {
    std::string out;
    for (size_t i = 0; i < text.size(); ++i) {
        u32 code = static_cast<u32>(text[i]);
        // Characters outside the first 65536 come as two halves on Windows.
        if (code >= 0xD800 && code < 0xDC00 && i + 1 < text.size()) {
            code = 0x10000 + ((code - 0xD800) << 10) + (static_cast<u32>(text[++i]) - 0xDC00);
        }
        if (code < 0x80) {
            out += static_cast<char>(lower && code >= 'A' && code <= 'Z' ? code + ('a' - 'A') : code);
        } else if (code < 0x800) {
            out += static_cast<char>(0xC0 | (code >> 6));
            out += static_cast<char>(0x80 | (code & 0x3F));
        } else if (code < 0x10000) {
            out += static_cast<char>(0xE0 | (code >> 12));
            out += static_cast<char>(0x80 | ((code >> 6) & 0x3F));
            out += static_cast<char>(0x80 | (code & 0x3F));
        } else {
            out += static_cast<char>(0xF0 | (code >> 18));
            out += static_cast<char>(0x80 | ((code >> 12) & 0x3F));
            out += static_cast<char>(0x80 | ((code >> 6) & 0x3F));
            out += static_cast<char>(0x80 | (code & 0x3F));
        }
    }
    return out;
}

std::string LowerAscii(const char* text) {
    std::string out(text);
    for (char& ch : out) {
        if (ch >= 'A' && ch <= 'Z') {
            ch = static_cast<char>(ch + ('a' - 'A'));
        }
    }
    return out;
}

// The graphics card to use: the one the player named (gpu_name) when it can do the job, else a
// discrete one when there is a choice, with a queue that can both draw and show pictures in our
// window.
bool PickDevice(Context& c, std::string* error) {
    u32 count = 0;
    Vk::vkEnumeratePhysicalDevices(c.instance, &count, nullptr);
    std::vector<VkPhysicalDevice> devices(count);
    Vk::vkEnumeratePhysicalDevices(c.instance, &count, devices.data());
    const std::string wanted = Utf8(Config::Get().gpu_name, true);
    int best_score = -1;
    VkPhysicalDeviceProperties chosen{};
    for (const VkPhysicalDevice device : devices) {
        VkPhysicalDeviceProperties properties;
        Vk::vkGetPhysicalDeviceProperties(device, &properties);
        if (properties.apiVersion < VK_API_VERSION_1_3) {
            continue;
        }
        u32 family_count = 0;
        Vk::vkGetPhysicalDeviceQueueFamilyProperties(device, &family_count, nullptr);
        std::vector<VkQueueFamilyProperties> families(family_count);
        Vk::vkGetPhysicalDeviceQueueFamilyProperties(device, &family_count, families.data());
        for (u32 family = 0; family < family_count; ++family) {
            VkBool32 can_present = VK_FALSE;
            Vk::vkGetPhysicalDeviceSurfaceSupportKHR(device, family, c.surface, &can_present);
            const bool usable = (families[family].queueFlags & VK_QUEUE_GRAPHICS_BIT) != 0 &&
                                (families[family].queueFlags & VK_QUEUE_COMPUTE_BIT) != 0 &&
                                can_present == VK_TRUE;
            if (!usable) {
                continue;
            }
            // The card the player named comes before any other; among the rest, a separate card
            // before one built into the processor; the first of equals wins.
            const bool named = !wanted.empty() &&
                               LowerAscii(properties.deviceName).find(wanted) != std::string::npos;
            const int score = (named ? 10 : 0) +
                              (properties.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU ? 2
                               : properties.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU ? 1
                                                                                                 : 0);
            if (score > best_score) {
                best_score = score;
                c.physical = device;
                c.queue_family = family;
                chosen = properties;
            }
            break;
        }
    }
    if (c.physical == VK_NULL_HANDLE) {
        if (error != nullptr) {
            *error = "no graphics card with Vulkan 1.3 can draw into the window";
        }
        return false;
    }
    if (!wanted.empty() && best_score < 10) {
        LOG_WARN(kLog, "gpu_name \"%s\": no graphics card that can run the game has that in its name; "
                       "the usual choice is used",
                 Utf8(Config::Get().gpu_name, false).c_str());
    }
    LOG_INFO(kLog, "graphics card: %s (Vulkan %u.%u.%u)", chosen.deviceName,
             VK_API_VERSION_MAJOR(chosen.apiVersion), VK_API_VERSION_MINOR(chosen.apiVersion),
             VK_API_VERSION_PATCH(chosen.apiVersion));
    return true;
}

bool CreateDevice(Context& c, std::string* error) {
    const std::vector<float> priorities(64, 1.0f);
    VkDeviceQueueCreateInfo queues[3] = {{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO},
                                         {VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO},
                                         {VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO}};
    u32 queue_infos = 1;
    VkDeviceQueueCreateInfo& queue = queues[0];
    queue.queueFamilyIndex = c.queue_family;
    queue.queueCount = 1;
    queue.pQueuePriorities = priorities.data();
    // frame_generation: more queues for the kit's own threads, which present and make pictures while
    // the renderer uses the first.
    const bool frame_generation = Config::Get().frame_generation != 0;
    const bool game_compute = Config::Get().gpu_compute_queue;
    std::vector<VkQueueFamilyProperties> families;
    if (frame_generation || game_compute) {
        u32 family_count = 0;
        Vk::vkGetPhysicalDeviceQueueFamilyProperties(c.physical, &family_count, nullptr);
        families.resize(family_count);
        Vk::vkGetPhysicalDeviceQueueFamilyProperties(c.physical, &family_count, families.data());
    }
    if (frame_generation) {
        const u32 family_count = static_cast<u32>(families.size());
        for (u32 i = 0; i < family_count; ++i) {
            LOG_INFO("fsr.fg", "queue family %u: %u queues, flags 0x%x%s", i, families[i].queueCount,
                     families[i].queueFlags, i == c.queue_family ? " (the port's)" : "");
        }
        if (Host::Dlssg::Wanted()) {
            // NVIDIA's: the graphics queues Streamline asks for right after the port's, and its compute
            // queues in a family of their own when the card has one without graphics (else after those).
            const Host::Dlssg::Queues needs = Host::Dlssg::DeviceQueues(c.physical);
            u32 compute_family = c.queue_family;
            u32 compute_first = 1 + needs.graphics;
            for (u32 i = 0; i < family_count && needs.compute != 0; ++i) {
                if ((families[i].queueFlags & VK_QUEUE_COMPUTE_BIT) != 0 &&
                    (families[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) == 0 && families[i].queueCount >= needs.compute) {
                    compute_family = i;
                    compute_first = 0;
                    break;
                }
            }
            const u32 graphics_count = 1 + needs.graphics + (compute_family == c.queue_family ? needs.compute : 0);
            const bool placed = c.queue_family < family_count && graphics_count <= families[c.queue_family].queueCount &&
                                graphics_count <= priorities.size() && needs.compute <= priorities.size();
            if (placed) {
                queue.queueCount = graphics_count;
                if (compute_family != c.queue_family) {
                    queues[1].queueFamilyIndex = compute_family;
                    queues[1].queueCount = needs.compute;
                    queues[1].pQueuePriorities = priorities.data();
                    queue_infos = 2;
                }
            }
            Host::Dlssg::PlaceQueues(placed, compute_family, compute_first);
        } else if (c.queue_family < family_count && families[c.queue_family].queueCount >= 4) {
            // AMD's: one each for its three jobs, of the same family (the kit is told to use the port's
            // only inside the renderer's own calls). The kit refused one queue shared by the three (card
            // test of 05/12/2026), so a family of fewer than four means no frame generation.
            queue.queueCount = 4;
        }
    }
    u32 available_count = 0;
    Vk::vkEnumerateDeviceExtensionProperties(c.physical, nullptr, &available_count, nullptr);
    std::vector<VkExtensionProperties> available(available_count);
    Vk::vkEnumerateDeviceExtensionProperties(c.physical, nullptr, &available_count,
                                             available.data());
    const auto has = [&](const char* name) {
        for (const VkExtensionProperties& extension : available) {
            if (std::strcmp(extension.extensionName, name) == 0) {
                return true;
            }
        }
        return false;
    };
    Graphics& g = c.graphics;
    std::vector<const char*> extensions = {VK_KHR_SWAPCHAIN_EXTENSION_NAME};
    const bool host_memory = has(VK_EXT_EXTERNAL_MEMORY_HOST_EXTENSION_NAME);
    g.transform_feedback = has(VK_EXT_TRANSFORM_FEEDBACK_EXTENSION_NAME);
    g.depth_clip_control = has(VK_EXT_DEPTH_CLIP_CONTROL_EXTENSION_NAME);

    VkPhysicalDeviceFeatures2 features{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
    VkPhysicalDeviceFeatures2 offered{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
    VkPhysicalDeviceVulkan12Features offered12{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
    offered.pNext = &offered12;
    VkPhysicalDeviceVulkan13Features offered13{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
    // A draw that reads a picture it also draws into (the game's decals read the material
    // pictures they blend into): the picture stays where it is, in a layout made for that,
    // instead of being copied first.
    VkPhysicalDeviceAttachmentFeedbackLoopLayoutFeaturesEXT offered_loop{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ATTACHMENT_FEEDBACK_LOOP_LAYOUT_FEATURES_EXT};
    VkPhysicalDeviceAttachmentFeedbackLoopDynamicStateFeaturesEXT offered_loop_state{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ATTACHMENT_FEEDBACK_LOOP_DYNAMIC_STATE_FEATURES_EXT};
    const bool loop_extensions = has(VK_EXT_ATTACHMENT_FEEDBACK_LOOP_LAYOUT_EXTENSION_NAME) &&
                                 has(VK_EXT_ATTACHMENT_FEEDBACK_LOOP_DYNAMIC_STATE_EXTENSION_NAME);
    if (loop_extensions) {
        offered12.pNext = &offered_loop;
        offered_loop.pNext = &offered_loop_state;
    }
    if (Config::Get().fsr_files || Host::Dlssg::Wanted()) {
        offered13.pNext = offered12.pNext;
        offered12.pNext = &offered13;
    }
    Vk::vkGetPhysicalDeviceFeatures2(c.physical, &offered);
    g.feedback_loop = loop_extensions && offered_loop.attachmentFeedbackLoopLayout == VK_TRUE &&
                      offered_loop_state.attachmentFeedbackLoopDynamicState == VK_TRUE;
    // The big array of the game's textures as slots the card looks up by number when a program
    // runs, instead of a table the driver prepares whenever a program that names the array is
    // bound (which costs several microseconds a draw).
    VkPhysicalDeviceVulkan12Features features12{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
    g.slot_arrays = offered12.descriptorIndexing == VK_TRUE &&
                    offered12.descriptorBindingSampledImageUpdateAfterBind == VK_TRUE &&
                    offered12.descriptorBindingPartiallyBound == VK_TRUE &&
                    offered12.descriptorBindingUpdateUnusedWhilePending == VK_TRUE &&
                    offered12.runtimeDescriptorArray == VK_TRUE;
    g.timeline = offered12.timelineSemaphore == VK_TRUE;
    u32 game_compute_index = 0;
    u32 game_compute_family = ~0u;
    if (game_compute && g.timeline) {
        for (u32 family = 0; family < families.size(); ++family) {
            const auto& properties = families[family];
            if ((properties.queueFlags & (VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT)) != VK_QUEUE_COMPUTE_BIT) {
                continue;
            }
            auto* request = std::find_if(queues, queues + queue_infos, [family](const auto& entry) {
                return entry.queueFamilyIndex == family;
            });
            const u32 used = request == queues + queue_infos ? 0 : request->queueCount;
            if (used >= properties.queueCount || used >= priorities.size()) {
                continue;
            }
            if (used == 0) {
                ++queue_infos;
                request->queueFamilyIndex = family;
                request->pQueuePriorities = priorities.data();
            }
            request->queueCount = used + 1;
            game_compute_family = family;
            game_compute_index = used;
            break;
        }
    }
    g.byte_stores = offered12.shaderInt8 == VK_TRUE && offered12.storageBuffer8BitAccess == VK_TRUE;
    features12.shaderInt8 = offered12.shaderInt8;
    features12.storageBuffer8BitAccess = offered12.storageBuffer8BitAccess;
    features12.timelineSemaphore = offered12.timelineSemaphore;
    // The game's occlusion counters (Renderer::OcclusionDump) count samples, not only "any".
    g.occlusion_precise = offered.features.occlusionQueryPrecise == VK_TRUE;
    features.features.occlusionQueryPrecise = offered.features.occlusionQueryPrecise;
    // Indirect draws (the counts in the game's memory): several in one call, and a first
    // instance other than 0.
    g.multi_draw_indirect = offered.features.multiDrawIndirect == VK_TRUE;
    features.features.multiDrawIndirect = offered.features.multiDrawIndirect;
    features.features.drawIndirectFirstInstance = offered.features.drawIndirectFirstInstance;
    // Blending with two colours from the pixel program (the game's lit translucent surfaces add
    // their light and darken what is behind by a colour of their own).
    g.dual_source_blend = offered.features.dualSrcBlend == VK_TRUE;
    features.features.dualSrcBlend = offered.features.dualSrcBlend;
    if (g.slot_arrays) {
        features12.descriptorIndexing = VK_TRUE;
        features12.descriptorBindingSampledImageUpdateAfterBind = VK_TRUE;
        features12.descriptorBindingPartiallyBound = VK_TRUE;
        features12.descriptorBindingUpdateUnusedWhilePending = VK_TRUE;
        features12.runtimeDescriptorArray = VK_TRUE;
        features12.shaderSampledImageArrayNonUniformIndexing = offered12.shaderSampledImageArrayNonUniformIndexing;
    }
    // For the game's textures: block-compressed formats, anisotropic filtering, and arrays of
    // textures indexed by a number that is only known when a draw runs.
    features.features.textureCompressionBC = offered.features.textureCompressionBC;
    features.features.samplerAnisotropy = offered.features.samplerAnisotropy;
    features.features.shaderSampledImageArrayDynamicIndexing =
        offered.features.shaderSampledImageArrayDynamicIndexing;
    // The game's colour targets each have their own write mask.
    features.features.independentBlend = offered.features.independentBlend;
    // State of the game's draws: a depth range test, depth clamping, a limit on the depth offset.
    features.features.depthBounds = offered.features.depthBounds;
    features.features.depthClamp = offered.features.depthClamp;
    features.features.shaderClipDistance = offered.features.shaderClipDistance; // the game's user clip plane
    g.clip_distance = offered.features.shaderClipDistance == VK_TRUE;
    features.features.depthBiasClamp = offered.features.depthBiasClamp;
    // Pixel and compute programs that write to memory and to textures.
    features.features.fragmentStoresAndAtomics = offered.features.fragmentStoresAndAtomics;
    // A vertex program that writes memory (the game's 63DC0A0C keeps a number per vertex in a
    // buffer it writes back; Gcn::SetVertexStores).
    features.features.vertexPipelineStoresAndAtomics = offered.features.vertexPipelineStoresAndAtomics;
    g.vertex_stores = offered.features.vertexPipelineStoresAndAtomics == VK_TRUE;
    features.features.shaderStorageImageWriteWithoutFormat =
        offered.features.shaderStorageImageWriteWithoutFormat;
    if (Config::Get().pixel_stores && features.features.fragmentStoresAndAtomics &&
        features.features.shaderStorageImageWriteWithoutFormat) {
        VkFormatProperties3 format3{VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_3};
        VkFormatProperties2 format2{VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_2};
        format2.pNext = &format3;
        Vk::vkGetPhysicalDeviceFormatProperties2(c.physical, VK_FORMAT_R16G16B16A16_SFLOAT, &format2); // g.physical is set later
        g.fragment_stores = (format3.optimalTilingFeatures & VK_FORMAT_FEATURE_2_STORAGE_WRITE_WITHOUT_FORMAT_BIT) != 0;
    }
    features.features.shaderStorageImageExtendedFormats = offered.features.shaderStorageImageExtendedFormats;
    features.features.shaderFloat64 = offered.features.shaderFloat64; // one compute program needs it
    // gpu_mirror_sparse (05/12/2026): the card's copy of the game's memory as a sparse buffer, with card
    // memory only under the blocks that ever held data. Needs sparse buffers on the port's own queue,
    // and the parts with no memory under them reading zero (as the bytes they stand for are).
    if (Config::Get().gpu_mirror_sparse) {
        VkPhysicalDeviceProperties sparse_properties{};
        Vk::vkGetPhysicalDeviceProperties(c.physical, &sparse_properties);
        u32 family_count = 0;
        Vk::vkGetPhysicalDeviceQueueFamilyProperties(c.physical, &family_count, nullptr);
        std::vector<VkQueueFamilyProperties> sparse_families(family_count);
        Vk::vkGetPhysicalDeviceQueueFamilyProperties(c.physical, &family_count, sparse_families.data());
        const bool queue_binds = c.queue_family < family_count &&
                                 (sparse_families[c.queue_family].queueFlags & VK_QUEUE_SPARSE_BINDING_BIT) != 0;
        g.sparse_mirror = queue_binds && offered.features.sparseBinding == VK_TRUE &&
                          offered.features.sparseResidencyBuffer == VK_TRUE &&
                          sparse_properties.sparseProperties.residencyNonResidentStrict == VK_TRUE;
        if (g.sparse_mirror) {
            features.features.sparseBinding = VK_TRUE;
            features.features.sparseResidencyBuffer = VK_TRUE;
        } else {
            LOG_INFO(kLog, "gpu_mirror_sparse: the card cannot (sparse binding on the queue %d, sparse buffers %d, "
                           "unbound parts read zero %d): the whole copy is kept",
                     queue_binds ? 1 : 0, offered.features.sparseResidencyBuffer == VK_TRUE ? 1 : 0,
                     sparse_properties.sparseProperties.residencyNonResidentStrict == VK_TRUE ? 1 : 0);
        }
    }
    g.depth_bounds = offered.features.depthBounds == VK_TRUE;
    g.depth_clamp = offered.features.depthClamp == VK_TRUE;
    VkPhysicalDeviceVulkan13Features features13{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
    features13.dynamicRendering = VK_TRUE;
    features13.synchronization2 = VK_TRUE;
    if (Config::Get().fsr_files || Host::Dlssg::Wanted()) { // DLSS-G tags the depth in a shader-read layout too
        features12.separateDepthStencilLayouts = offered12.separateDepthStencilLayouts;
        c.fsr_separate_depth_stencil = features12.separateDepthStencilLayouts == VK_TRUE;
        features12.shaderFloat16 = offered12.shaderFloat16;
        features.features.shaderInt16 = offered.features.shaderInt16;
        features13.subgroupSizeControl = offered13.subgroupSizeControl;
        features13.computeFullSubgroups = offered13.computeFullSubgroups;
    }
    features.pNext = &features13;
    VkPhysicalDeviceTransformFeedbackFeaturesEXT feedback{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TRANSFORM_FEEDBACK_FEATURES_EXT};
    feedback.transformFeedback = VK_TRUE;
    VkPhysicalDeviceDepthClipControlFeaturesEXT clip_control{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DEPTH_CLIP_CONTROL_FEATURES_EXT};
    clip_control.depthClipControl = VK_TRUE;
    features13.pNext = &features12;
    void** chain = &features12.pNext;
    if (host_memory) {
        extensions.push_back(VK_EXT_EXTERNAL_MEMORY_HOST_EXTENSION_NAME);
    }
    if (g.transform_feedback) {
        extensions.push_back(VK_EXT_TRANSFORM_FEEDBACK_EXTENSION_NAME);
        *chain = &feedback;
        chain = &feedback.pNext;
    }
    if (g.depth_clip_control) {
        extensions.push_back(VK_EXT_DEPTH_CLIP_CONTROL_EXTENSION_NAME);
        *chain = &clip_control;
        chain = &clip_control.pNext;
    }
    VkPhysicalDeviceAttachmentFeedbackLoopLayoutFeaturesEXT loop{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ATTACHMENT_FEEDBACK_LOOP_LAYOUT_FEATURES_EXT};
    loop.attachmentFeedbackLoopLayout = VK_TRUE;
    VkPhysicalDeviceAttachmentFeedbackLoopDynamicStateFeaturesEXT loop_state{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ATTACHMENT_FEEDBACK_LOOP_DYNAMIC_STATE_FEATURES_EXT};
    loop_state.attachmentFeedbackLoopDynamicState = VK_TRUE;
    if (g.feedback_loop) {
        extensions.push_back(VK_EXT_ATTACHMENT_FEEDBACK_LOOP_LAYOUT_EXTENSION_NAME);
        extensions.push_back(VK_EXT_ATTACHMENT_FEEDBACK_LOOP_DYNAMIC_STATE_EXTENSION_NAME);
        *chain = &loop;
        loop.pNext = &loop_state;
        chain = &loop_state.pNext;
    }
    // gpu_pipeline_stats (a measuring aid): the driver reports, for each compute program it
    // compiles, the registers and shared memory it uses, which decide how many groups run at once.
    VkPhysicalDevicePipelineExecutablePropertiesFeaturesKHR executable{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PIPELINE_EXECUTABLE_PROPERTIES_FEATURES_KHR};
    executable.pipelineExecutableInfo = VK_TRUE;
    g.pipeline_stats = Config::Get().gpu_pipeline_stats && has(VK_KHR_PIPELINE_EXECUTABLE_PROPERTIES_EXTENSION_NAME);
    if (g.pipeline_stats) {
        extensions.push_back(VK_KHR_PIPELINE_EXECUTABLE_PROPERTIES_EXTENSION_NAME);
        *chain = &executable;
        chain = &executable.pNext;
    }
    // AMD's FSR kit (SDK 2.4.0): some of its compute programs declare derivatives in a compute
    // shader (ComputeDerivativeGroupLinearKHR), which needs VK_KHR_compute_shader_derivatives and its
    // feature (validation, card test of 05/12/2026). Asked for only when the card offers both.
    VkPhysicalDeviceComputeShaderDerivativesFeaturesKHR derivatives{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_COMPUTE_SHADER_DERIVATIVES_FEATURES_KHR};
    if (Config::Get().fsr_files && has(VK_KHR_COMPUTE_SHADER_DERIVATIVES_EXTENSION_NAME)) {
        VkPhysicalDeviceComputeShaderDerivativesFeaturesKHR offered_derivatives{
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_COMPUTE_SHADER_DERIVATIVES_FEATURES_KHR};
        VkPhysicalDeviceFeatures2 query{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
        query.pNext = &offered_derivatives;
        Vk::vkGetPhysicalDeviceFeatures2(c.physical, &query);
        if (offered_derivatives.computeDerivativeGroupLinear == VK_TRUE) {
            extensions.push_back(VK_KHR_COMPUTE_SHADER_DERIVATIVES_EXTENSION_NAME);
            derivatives.computeDerivativeGroupLinear = VK_TRUE;
            derivatives.computeDerivativeGroupQuads = offered_derivatives.computeDerivativeGroupQuads;
            *chain = &derivatives;
            chain = &derivatives.pNext;
        } else {
            LOG_INFO("fsr", "the card offers VK_KHR_compute_shader_derivatives without linear groups");
        }
    } else if (Config::Get().fsr_files) {
        LOG_INFO("fsr", "the card offers no VK_KHR_compute_shader_derivatives, which some of AMD's programs declare");
    }
    // DLSS (when the setting is on and the card can run it): NVIDIA's extensions, and buffer
    // addresses, which its programs use.
    if (Host::Dlss::AddDeviceExtensions(c.instance, c.physical, available, &extensions)) {
        features12.bufferDeviceAddress = offered12.bufferDeviceAddress;
    }
    // DLSS Frame Generation (frame_generation=dlss): what Streamline asked for, when the card offers it.
    Host::Dlssg::AddDeviceNeeds(available, &extensions, &features12, offered12, &features13, offered13);
    // How much of the card's memory Windows lets the port use now, and how much it uses
    // (VK_EXT_memory_budget, a query only): the memory line and the texture allowance follow it
    // (05/12/2026). Streamline may have asked for it already.
    // particle_timeline (a test, 06/12/2026): the card's clock read together with the PC's, to place the
    // card's times of the rings' batches beside the game's particle wait.
    g.calibrated_timestamps =
        Config::Get().particle_timeline && has(VK_EXT_CALIBRATED_TIMESTAMPS_EXTENSION_NAME);
    if (g.calibrated_timestamps) {
        extensions.push_back(VK_EXT_CALIBRATED_TIMESTAMPS_EXTENSION_NAME);
    }
    g.memory_budget = has(VK_EXT_MEMORY_BUDGET_EXTENSION_NAME);
    if (g.memory_budget && std::none_of(extensions.begin(), extensions.end(), [](const char* name) {
            return std::strcmp(name, VK_EXT_MEMORY_BUDGET_EXTENSION_NAME) == 0;
        })) {
        extensions.push_back(VK_EXT_MEMORY_BUDGET_EXTENSION_NAME);
    }
    // VK_NV_low_latency2 (Reflex, which Streamline asks for) requires VK_KHR_present_id with its feature
    // on (validation, card test of 05/12/2026): both when offered, else low_latency2 is left out.
    VkPhysicalDevicePresentIdFeaturesKHR present_id{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_ID_FEATURES_KHR};
    const auto low_latency2 = std::find_if(extensions.begin(), extensions.end(), [](const char* name) {
        return std::strcmp(name, VK_NV_LOW_LATENCY_2_EXTENSION_NAME) == 0;
    });
    if (low_latency2 != extensions.end()) {
        VkPhysicalDevicePresentIdFeaturesKHR offered_id{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_ID_FEATURES_KHR};
        VkPhysicalDeviceFeatures2 query{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
        query.pNext = &offered_id;
        if (has(VK_KHR_PRESENT_ID_EXTENSION_NAME)) {
            Vk::vkGetPhysicalDeviceFeatures2(c.physical, &query);
        }
        if (offered_id.presentId == VK_TRUE) {
            if (std::none_of(extensions.begin(), extensions.end(), [](const char* name) {
                    return std::strcmp(name, VK_KHR_PRESENT_ID_EXTENSION_NAME) == 0;
                })) {
                extensions.push_back(VK_KHR_PRESENT_ID_EXTENSION_NAME);
            }
            present_id.presentId = VK_TRUE;
            *chain = &present_id;
            chain = &present_id.pNext;
        } else {
            extensions.erase(low_latency2);
            LOG_WARN("dlss.fg", "the card offers no VK_KHR_present_id, which VK_NV_low_latency2 requires: that "
                                "extension is left out (Reflex may not run, and DLSS Frame Generation with it)");
        }
    }
    VkDeviceCreateInfo info{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    info.pNext = &features;
    info.queueCreateInfoCount = queue_infos;
    info.pQueueCreateInfos = queues;
    info.enabledExtensionCount = static_cast<u32>(extensions.size());
    info.ppEnabledExtensionNames = extensions.data();
    const VkResult result = Vk::vkCreateDevice(c.physical, &info, nullptr, &c.device);
    if (result != VK_SUCCESS) {
        return Fail(error, "vkCreateDevice", result);
    }
    if (!Vk::LoadDevice(c.device, error)) {
        return false;
    }
    Vk::vkGetDeviceQueue(c.device, c.queue_family, 0, &c.queue);
    if (game_compute_family != ~0u) {
        Vk::vkGetDeviceQueue(c.device, game_compute_family, game_compute_index, &g.compute_queue);
        g.compute_family = game_compute_family;
        g.compute_timestamps = families[game_compute_family].timestampValidBits != 0;
        LOG_INFO(kLog, "gpu_compute_queue: reserved family %u queue %u", game_compute_family, game_compute_index);
    } else if (game_compute) {
        LOG_WARN(kLog, "gpu_compute_queue: no spare compute-only queue or timeline semaphore support");
    }
    for (u32 i = 0; i < 3 && queue.queueCount == 4 && !Host::Dlssg::Wanted(); ++i) {
        Vk::vkGetDeviceQueue(c.device, c.queue_family, i + 1, &c.fg_queues[i]);
    }
    Host::Dlss::Start(c.instance, c.physical, c.device);
    Host::Dlssg::Start(c.instance, c.physical, c.device, c.queue_family);

    if (host_memory) {
        VkPhysicalDeviceExternalMemoryHostPropertiesEXT host{
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_MEMORY_HOST_PROPERTIES_EXT};
        VkPhysicalDeviceProperties2 properties{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};
        properties.pNext = &host;
        Vk::vkGetPhysicalDeviceProperties2(c.physical, &properties);
        g.host_pointer_alignment = host.minImportedHostPointerAlignment;
    }
    VkPhysicalDeviceProperties basic{};
    Vk::vkGetPhysicalDeviceProperties(c.physical, &basic);
    g.push_constant_bytes = basic.limits.maxPushConstantsSize;
    g.timestamp_period = basic.limits.timestampComputeAndGraphics != VK_FALSE ? basic.limits.timestampPeriod : 0.0f;
    g.instance = c.instance;
    g.physical = c.physical;
    g.device = c.device;
    g.queue = c.queue;
    g.queue_family = c.queue_family;
    Vk::vkGetPhysicalDeviceMemoryProperties(c.physical, &g.memory);
    LOG_INFO(kLog, "device: memory of this process %s (alignment %llu), vertex capture %s, "
                   "z from -w to w %s, user clip plane %s",
             host_memory ? "can be shared with the card" : "cannot be shared with the card",
             g.host_pointer_alignment, g.transform_feedback ? "yes" : "no",
             g.depth_clip_control ? "yes" : "no", g.clip_distance ? "yes" : "no");
    return true;
}

// The images of c.swapchain into c.images, a view and a semaphore for each into c.views and
// c.rendered. With frame generation on, the images are the kit's (its own stand-in function).
bool MakeImageObjects(Context& c, std::string* error) {
    const PFN_vkGetSwapchainImagesKHR get_images = c.fg_on ? c.fg_calls.get_images : Vk::vkGetSwapchainImagesKHR;
    u32 actual = 0;
    get_images(c.device, c.swapchain, &actual, nullptr);
    c.images.resize(actual);
    get_images(c.device, c.swapchain, &actual, c.images.data());
    c.views.assign(actual, VK_NULL_HANDLE);
    c.rendered.assign(actual, VK_NULL_HANDLE);
    const VkSemaphoreCreateInfo semaphore{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    for (u32 i = 0; i < actual; ++i) {
        VkImageViewCreateInfo view{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        view.image = c.images[i];
        view.viewType = VK_IMAGE_VIEW_TYPE_2D;
        view.format = c.format;
        view.subresourceRange = VkImageSubresourceRange{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        VkResult result = Vk::vkCreateImageView(c.device, &view, nullptr, &c.views[i]);
        if (result != VK_SUCCESS) {
            return Fail(error, "vkCreateImageView", result);
        }
        result = Vk::vkCreateSemaphore(c.device, &semaphore, nullptr, &c.rendered[i]);
        if (result != VK_SUCCESS) {
            return Fail(error, "vkCreateSemaphore", result);
        }
    }
    return true;
}

// The window's images at the surface's present size, with the settings of c.swapchain_info, into
// c.swapchain, c.images, c.views and c.rendered (one semaphore per image). `old`: the swapchain
// they replace, or none. Vulkan retires `old` once vkCreateSwapchainKHR is called, even when making
// the new one fails; `*old_retired` says whether it got that far (a window minimised since the
// caller read its size stops before, and `old` is then still the window's).
bool MakeSwapchain(Context& c, VkSwapchainKHR old, std::string* error, bool* old_retired = nullptr) {
    if (old_retired != nullptr) {
        *old_retired = false;
    }
    VkSurfaceCapabilitiesKHR caps{};
    VkResult result = Vk::vkGetPhysicalDeviceSurfaceCapabilitiesKHR(c.physical, c.surface, &caps);
    if (result != VK_SUCCESS) {
        return Fail(error, "vkGetPhysicalDeviceSurfaceCapabilitiesKHR", result);
    }
    VkExtent2D extent = caps.currentExtent;
    if (extent.width == 0xFFFFFFFFu) { // the surface takes the size of the swapchain: the window's
        RECT client{};
        GetClientRect(static_cast<HWND>(c.window.hwnd), &client);
        extent = VkExtent2D{static_cast<u32>(client.right - client.left), static_cast<u32>(client.bottom - client.top)};
        extent.width = std::clamp(extent.width, caps.minImageExtent.width, caps.maxImageExtent.width);
        extent.height = std::clamp(extent.height, caps.minImageExtent.height, caps.maxImageExtent.height);
    }
    if (extent.width == 0 || extent.height == 0) {
        if (error != nullptr) {
            *error = "the window has no area to draw into (minimised)";
        }
        return false;
    }
    VkSwapchainCreateInfoKHR info = c.swapchain_info;
    info.imageExtent = extent;
    info.preTransform = caps.currentTransform;
    info.oldSwapchain = old;
    if (info.minImageCount < caps.minImageCount) {
        info.minImageCount = caps.minImageCount;
    }
    if (caps.maxImageCount != 0 && info.minImageCount > caps.maxImageCount) {
        info.minImageCount = caps.maxImageCount;
    }
    if (old_retired != nullptr) {
        *old_retired = old != VK_NULL_HANDLE;
    }
    result = Vk::vkCreateSwapchainKHR(c.device, &info, nullptr, &c.swapchain);
    if (result != VK_SUCCESS) {
        c.swapchain = VK_NULL_HANDLE;
        return Fail(error, "vkCreateSwapchainKHR", result);
    }
    c.extent = extent;
    c.made_info = info;
    return MakeImageObjects(c, error);
}

// The window changed size, or the surface said the images no longer fit: new ones at the
// surface's size. The old swapchain and what goes with it wait in c.retired for the card to be
// done with them (ReleaseRetired). Nothing when minimised (no size), or when only "suboptimal"
// was said and the size is the same. False when the window has no swapchain now (tried again
// before the next picture).
bool Rebuild(Context& c) {
    VkSurfaceCapabilitiesKHR caps{};
    if (Vk::vkGetPhysicalDeviceSurfaceCapabilitiesKHR(c.physical, c.surface, &caps) != VK_SUCCESS ||
        caps.currentExtent.width == 0 || caps.currentExtent.height == 0) {
        return c.swapchain != VK_NULL_HANDLE; // minimised: later, when it has a size again
    }
    const bool same = caps.currentExtent.width == c.extent.width && caps.currentExtent.height == c.extent.height;
    if (c.swapchain != VK_NULL_HANDLE && same && !c.out_of_date) {
        c.suboptimal = false;
        return true;
    }
    Retired old;
    old.swapchain = c.swapchain;
    old.views = std::move(c.views);
    old.rendered = std::move(c.rendered);
    std::vector<VkImage> old_images = std::move(c.images);
    const VkExtent2D before = c.extent;
    c.swapchain = VK_NULL_HANDLE;
    c.images.clear();
    c.views.clear();
    c.rendered.clear();
    std::string error;
    bool old_retired = false;
    const bool made = MakeSwapchain(c, old.swapchain, &error, &old_retired);
    if (!made && !old_retired && old.swapchain != VK_NULL_HANDLE) {
        // Minimised between the two reads of the size (review of 28/11): the old swapchain was not
        // handed to Vulkan, so it stays the window's, as when minimised before (above); a new one
        // made beside it later would break the rule of one live swapchain per window.
        c.swapchain = old.swapchain;
        c.images = std::move(old_images);
        c.views = std::move(old.views);
        c.rendered = std::move(old.rendered);
        c.extent = before;
        return true;
    }
    if (old.swapchain != VK_NULL_HANDLE) {
        c.retired.push_back(std::move(old));
    }
    c.out_of_date = !made;
    c.suboptimal = false;
    if (made) {
        LOG_INFO(kLog, "the window is %ux%u now (was %ux%u): swapchain made again, %zu images", c.extent.width,
                 c.extent.height, before.width, before.height, c.images.size());
    } else {
        LOG_WARN(kLog, "the window's new size: %s (tried again before the next picture)", error.c_str());
    }
    return made;
}

// Swapchains replaced a few pictures ago: the card is done with them. (The two functions that
// destroy them are not among those host/vk.h loads for everyone.)
void ReleaseRetired(Context& c) {
    if (c.retired.empty()) {
        return;
    }
    static const auto destroy_semaphore =
        reinterpret_cast<PFN_vkDestroySemaphore>(Vk::vkGetDeviceProcAddr(c.device, "vkDestroySemaphore"));
    static const auto destroy_swapchain =
        reinterpret_cast<PFN_vkDestroySwapchainKHR>(Vk::vkGetDeviceProcAddr(c.device, "vkDestroySwapchainKHR"));
    for (size_t i = 0; i < c.retired.size();) {
        Retired& old = c.retired[i];
        if (old.pictures_left-- != 0) {
            ++i;
            continue;
        }
        for (const VkImageView view : old.views) {
            Vk::vkDestroyImageView(c.device, view, nullptr);
        }
        for (const VkSemaphore semaphore : old.rendered) {
            if (destroy_semaphore != nullptr) {
                destroy_semaphore(c.device, semaphore, nullptr);
            }
        }
        if (destroy_swapchain != nullptr) {
            destroy_swapchain(c.device, old.swapchain, nullptr);
        }
        c.retired.erase(c.retired.begin() + static_cast<std::ptrdiff_t>(i));
    }
}

// Before a picture: the swapchain made again when the window's size changed or the surface asked.
// False when there is no swapchain to draw into now.
bool FitSwapchain(Context& c) {
    ReleaseRetired(c);
    if (c.fg_on) {
        // The kit's swapchain is made again only when the renderer has let the card finish
        // (AcquireTarget with `idle`, asked for by FrameGenerationWantsIdle): here it is only noted.
        if (Window::TakeResized()) {
            c.fg_resize = true;
        }
        if (c.suboptimal) { // "may not fit": made again only when the size really changed
            VkSurfaceCapabilitiesKHR caps{};
            if (Vk::vkGetPhysicalDeviceSurfaceCapabilitiesKHR(c.physical, c.surface, &caps) == VK_SUCCESS &&
                caps.currentExtent.width != 0xFFFFFFFFu &&
                (caps.currentExtent.width != c.extent.width || caps.currentExtent.height != c.extent.height)) {
                c.fg_resize = true;
            }
            c.suboptimal = false;
        }
        return c.swapchain != VK_NULL_HANDLE && !c.images.empty();
    }
    if (Window::TakeResized() || c.out_of_date || c.suboptimal || c.swapchain == VK_NULL_HANDLE) {
        Rebuild(c);
    }
    return c.swapchain != VK_NULL_HANDLE;
}

// The views and semaphores of the window's images, at once (the card must be done with them).
void DestroyImageObjects(Context& c) {
    static const auto destroy_semaphore =
        reinterpret_cast<PFN_vkDestroySemaphore>(Vk::vkGetDeviceProcAddr(c.device, "vkDestroySemaphore"));
    for (const VkImageView view : c.views) {
        Vk::vkDestroyImageView(c.device, view, nullptr);
    }
    for (const VkSemaphore semaphore : c.rendered) {
        if (destroy_semaphore != nullptr && semaphore != VK_NULL_HANDLE) {
            destroy_semaphore(c.device, semaphore, nullptr);
        }
    }
    c.images.clear();
    c.views.clear();
    c.rendered.clear();
}

// Frame generation could not start: said once, in the log and on the screen; the window keeps (or
// makes again) a swapchain of its own and works as with the setting off.
void FrameGenerationCannot(Context& c, const char* why) {
    c.fg_failed = true;
    LOG_WARN("fsr.fg", "frame generation cannot start: %s; the game runs without it", why);
    Host::Notice::Show(L"Frame generation could not start:\nthe game runs without it", 5000);
}

// The size the window's images get now: the surface's, or the window's when the surface leaves it
// to the swapchain. 0x0 when minimised.
VkExtent2D SurfaceExtent(Context& c, const VkSurfaceCapabilitiesKHR& caps) {
    VkExtent2D extent = caps.currentExtent;
    if (extent.width == 0xFFFFFFFFu) {
        RECT client{};
        GetClientRect(static_cast<HWND>(c.window.hwnd), &client);
        extent = VkExtent2D{static_cast<u32>(client.right - client.left), static_cast<u32>(client.bottom - client.top)};
        extent.width = std::clamp(extent.width, caps.minImageExtent.width, caps.maxImageExtent.width);
        extent.height = std::clamp(extent.height, caps.minImageExtent.height, caps.maxImageExtent.height);
    }
    return extent;
}

// The kit takes the window over. Called with the card idle as far as the port is concerned (the
// renderer waited for all its batches) and on the only thread that uses the queue now.
void StartFrameGeneration(Context& c) {
    const Config::Settings& config = Config::Get();
    if (config.dlss == 0 && config.fsr == 0) {
        FrameGenerationCannot(c, "it takes the upscaler's depth and motion: dlss or fsr must be on");
        return;
    }
    const bool nvidia = Host::Dlssg::Wanted(); // frame_generation=dlss, else AMD's
    if (!nvidia && !config.fsr_files) {
        FrameGenerationCannot(c, "ssn_fsr.dll and AMD's FSR DLLs are not beside the program");
        return;
    }
    if (!c.fsr_separate_depth_stencil) {
        FrameGenerationCannot(c, "the graphics card lacks separateDepthStencilLayouts (the kit reads the depth)");
        return;
    }
    if (!nvidia && c.fg_queues[0] == VK_NULL_HANDLE) {
        FrameGenerationCannot(c, "the graphics card's queue family has fewer than four queues; the kit needs one "
                                 "for each of its three jobs besides the port's");
        return;
    }
    const SsnFsrFgApi* api = Host::Upscaler::FrameGenerationApi();
    if (api == nullptr) {
        FrameGenerationCannot(c, nvidia ? Host::Dlssg::Why() : "ssn_fsr.dll has no frame generation");
        return;
    }
    if (c.swapchain == VK_NULL_HANDLE || c.images.empty()) {
        return; // minimised, or its size being made: at the next idle moment
    }
    // The kit makes the window's swapchain; the window may have one at a time, so the port's own
    // goes first, with the ones replaced before (the card is done with all of them after this wait).
    Vk::vkQueueWaitIdle(c.queue);
    static const auto destroy_swapchain =
        reinterpret_cast<PFN_vkDestroySwapchainKHR>(Vk::vkGetDeviceProcAddr(c.device, "vkDestroySwapchainKHR"));
    for (Retired& old : c.retired) {
        old.pictures_left = 0;
    }
    ReleaseRetired(c);
    DestroyImageObjects(c);
    if (destroy_swapchain != nullptr) {
        destroy_swapchain(c.device, c.swapchain, nullptr);
    }
    c.swapchain = VK_NULL_HANDLE;
    SsnFsrFgStart start{};
    start.physical = c.physical;
    start.device = c.device;
    start.get_device_proc = Vk::vkGetDeviceProcAddr;
    start.log = [](const char* line) { LOG_INFO("fsr.fg", "%s", line); };
    start.game_queue = c.queue;
    start.queue_family = c.queue_family;
    start.create_info = c.made_info;
    start.create_info.oldSwapchain = VK_NULL_HANDLE;
    start.max_render_width = 1920; // the game's finished picture; the scene is at most that
    start.max_render_height = 1080;
    start.instance = c.instance;
    start.window = c.window.hwnd;
    // The present mode: the window's own first, then the ones the kit may take instead (the port
    // asks for MAILBOX with gpu_view, and the kit's swapchain refused it on the first card test).
    u32 mode_count = 0;
    Vk::vkGetPhysicalDeviceSurfacePresentModesKHR(c.physical, c.surface, &mode_count, nullptr);
    std::vector<VkPresentModeKHR> offered(mode_count);
    Vk::vkGetPhysicalDeviceSurfacePresentModesKHR(c.physical, c.surface, &mode_count, offered.data());
    std::vector<VkPresentModeKHR> modes = {start.create_info.presentMode};
    for (const VkPresentModeKHR mode : {VK_PRESENT_MODE_IMMEDIATE_KHR, VK_PRESENT_MODE_FIFO_KHR}) {
        if (std::find(modes.begin(), modes.end(), mode) == modes.end() &&
            std::find(offered.begin(), offered.end(), mode) != offered.end()) {
            modes.push_back(mode);
        }
    }
    for (int i = 0; i < 3; ++i) {
        start.kit_queues[i] = c.fg_queues[i];
    }
    SsnFsrSwapchain made{};
    bool started = false;
    for (const VkPresentModeKHR mode : modes) {
        start.create_info.presentMode = mode;
        if (api->start(&start, &made) != 0) {
            started = true;
            break;
        }
        LOG_INFO("fsr.fg", "the kit refused a swapchain with present mode %d (0 immediate, 1 mailbox, 2 fifo)",
                 static_cast<int>(mode));
    }
    if (!started) {
        c.out_of_date = true; // the window's own swapchain is made again before the next picture
        FrameGenerationCannot(c, nvidia ? "NVIDIA's kit refused it (the lines above say why)"
                                        : "AMD's kit refused it (the lines above say why)");
        return;
    }
    if (made.surface != VK_NULL_HANDLE && made.surface != c.surface) {
        // NVIDIA's kit made its own surface for the window (it learns the window from it): the kit's
        // is the window's from here on (the port's stays, without a swapchain, until the program ends).
        c.surface = made.surface;
        c.made_info.surface = made.surface;
    }
    c.made_info.presentMode = start.create_info.presentMode;
    c.fg_calls = made;
    c.swapchain = made.swapchain;
    c.fg_on = true;
    c.out_of_date = c.suboptimal = c.fg_resize = false;
    std::string error;
    if (!MakeImageObjects(c, &error)) {
        LOG_ERROR("fsr.fg", "the kit's swapchain: %s (made again at the next idle moment)", error.c_str());
        c.fg_resize = true;
    }
    Host::Upscaler::SetFrameGenerationOn(true);
    LOG_INFO("fsr.fg", "frame generation on: the kit's swapchain has %zu images of %ux%u, present mode %d; the "
                       "kit works on queues 1 to 3 of family %u",
             c.images.size(), c.extent.width, c.extent.height, static_cast<int>(c.made_info.presentMode),
             c.queue_family);
}

// A new window size with frame generation on: the kit's swapchain and its context made again.
// Called as StartFrameGeneration is.
void ResizeFrameGeneration(Context& c) {
    VkSurfaceCapabilitiesKHR caps{};
    if (Vk::vkGetPhysicalDeviceSurfaceCapabilitiesKHR(c.physical, c.surface, &caps) != VK_SUCCESS) {
        return;
    }
    const VkExtent2D extent = SurfaceExtent(c, caps);
    if (extent.width == 0 || extent.height == 0) {
        return; // minimised: when it has a size again
    }
    if (c.swapchain != VK_NULL_HANDLE && !c.images.empty() && !c.out_of_date && extent.width == c.extent.width &&
        extent.height == c.extent.height) {
        c.fg_resize = false; // the same size after all
        return;
    }
    const SsnFsrFgApi* api = Host::Upscaler::FrameGenerationApi();
    api->wait(); // the kit has shown every picture it was given
    Vk::vkQueueWaitIdle(c.queue);
    DestroyImageObjects(c);
    VkSwapchainCreateInfoKHR info = c.made_info;
    info.imageExtent = extent;
    info.preTransform = caps.currentTransform;
    info.oldSwapchain = VK_NULL_HANDLE;
    SsnFsrSwapchain made{};
    const bool ok = api->resize(&info, &made) != 0;
    const VkExtent2D before = c.extent;
    c.swapchain = ok ? made.swapchain : VK_NULL_HANDLE;
    std::string error;
    if (ok) {
        c.fg_calls = made;
        c.extent = extent;
        c.made_info = info;
    }
    if (!ok || !MakeImageObjects(c, &error)) {
        c.fg_resize = true; // tried again at the next idle moment; until then no picture is shown
        if (!c.fg_resize_logged) {
            c.fg_resize_logged = true;
            LOG_ERROR("fsr.fg", "the kit's swapchain could not be made at %ux%u%s%s (tried again each frame)",
                      extent.width, extent.height, error.empty() ? "" : ": ", error.c_str());
        }
        return;
    }
    c.fg_resize = c.out_of_date = c.suboptimal = false;
    c.fg_resize_logged = false;
    LOG_INFO("fsr.fg", "the window is %ux%u now (was %ux%u): the kit's swapchain made again, %zu images",
             c.extent.width, c.extent.height, before.width, before.height, c.images.size());
}

bool CreateSwapchain(Context& c, std::string* error) {
    VkSurfaceCapabilitiesKHR caps{};
    const VkResult result = Vk::vkGetPhysicalDeviceSurfaceCapabilitiesKHR(c.physical, c.surface, &caps);
    if (result != VK_SUCCESS) {
        return Fail(error, "vkGetPhysicalDeviceSurfaceCapabilitiesKHR", result);
    }
    u32 format_count = 0;
    Vk::vkGetPhysicalDeviceSurfaceFormatsKHR(c.physical, c.surface, &format_count, nullptr);
    std::vector<VkSurfaceFormatKHR> formats(format_count);
    Vk::vkGetPhysicalDeviceSurfaceFormatsKHR(c.physical, c.surface, &format_count, formats.data());
    if (formats.empty()) {
        if (error != nullptr) {
            *error = "the window surface offers no picture format";
        }
        return false;
    }
    VkSurfaceFormatKHR chosen = formats[0];
    for (const VkSurfaceFormatKHR& format : formats) {
        if (format.format == VK_FORMAT_B8G8R8A8_UNORM &&
            format.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR) {
            chosen = format;
        }
    }
    c.format = chosen.format;
    // Two spare images for the flip that does not wait for the monitor (AcquireTarget); one, as
    // before 25/11/2026, when gpu_present_wait asks for the old behaviour.
    u32 image_count = caps.minImageCount + (Config::Get().gpu_present_wait ? 1 : 2);
    if (caps.maxImageCount != 0 && image_count > caps.maxImageCount) {
        image_count = caps.maxImageCount;
    }
    VkSwapchainCreateInfoKHR& info = c.swapchain_info;
    info.surface = c.surface;
    info.minImageCount = image_count;
    info.imageFormat = chosen.format;
    info.imageColorSpace = chosen.colorSpace;
    info.imageArrayLayers = 1;
    info.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    info.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
    info.compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    info.presentMode = VK_PRESENT_MODE_FIFO_KHR; // in step with the screen; always available
    if (Config::Get().gpu_view) {
        // The game sets the pace (one picture per flip): showing must never make it wait.
        u32 mode_count = 0;
        Vk::vkGetPhysicalDeviceSurfacePresentModesKHR(c.physical, c.surface, &mode_count, nullptr);
        std::vector<VkPresentModeKHR> modes(mode_count);
        Vk::vkGetPhysicalDeviceSurfacePresentModesKHR(c.physical, c.surface, &mode_count,
                                                      modes.data());
        for (const VkPresentModeKHR mode : modes) {
            if (mode == VK_PRESENT_MODE_MAILBOX_KHR) {
                info.presentMode = mode;
                break;
            }
            if (mode == VK_PRESENT_MODE_IMMEDIATE_KHR) {
                info.presentMode = mode;
            }
        }
    }
    info.clipped = VK_TRUE;
    if (!MakeSwapchain(c, VK_NULL_HANDLE, error)) {
        return false;
    }
    LOG_INFO(kLog, "swapchain: %zu images of %ux%u, format %d", c.images.size(), c.extent.width,
             c.extent.height, static_cast<int>(c.format));
    LOG_INFO(kLog, "swapchain: present mode %d (0 immediate, 1 mailbox, 2 fifo)", static_cast<int>(info.presentMode));
    return true;
}

bool CreateFrameObjects(Context& c, std::string* error) {
    VkCommandPoolCreateInfo pool{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    pool.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    pool.queueFamilyIndex = c.queue_family;
    VkResult result = Vk::vkCreateCommandPool(c.device, &pool, nullptr, &c.pool);
    if (result != VK_SUCCESS) {
        return Fail(error, "vkCreateCommandPool", result);
    }
    VkCommandBufferAllocateInfo allocate{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    allocate.commandPool = c.pool;
    allocate.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    allocate.commandBufferCount = 1;
    result = Vk::vkAllocateCommandBuffers(c.device, &allocate, &c.commands);
    if (result != VK_SUCCESS) {
        return Fail(error, "vkAllocateCommandBuffers", result);
    }
    VkSemaphoreCreateInfo semaphore{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    VkFenceCreateInfo fence{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    fence.flags = VK_FENCE_CREATE_SIGNALED_BIT;
    if ((result = Vk::vkCreateSemaphore(c.device, &semaphore, nullptr, &c.image_acquired)) !=
            VK_SUCCESS ||
        (result = Vk::vkCreateFence(c.device, &fence, nullptr, &c.frame_done)) != VK_SUCCESS) {
        return Fail(error, "creating the frame's semaphore and fence", result);
    }
    for (VkSemaphore& acquired : c.acquired_ring) {
        result = Vk::vkCreateSemaphore(c.device, &semaphore, nullptr, &acquired);
        if (result != VK_SUCCESS) {
            return Fail(error, "vkCreateSemaphore", result);
        }
    }
    return true;
}

// Memory both sides can reach, for pictures made on the CPU: `bytes` in a buffer to copy from.
bool CreateHostBuffer(Context& c, VkDeviceSize bytes, VkBuffer* buffer, VkDeviceMemory* memory_out, u32** pixels,
                      std::string* error) {
    VkBufferCreateInfo info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    info.size = bytes;
    info.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
    info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    VkResult result = Vk::vkCreateBuffer(c.device, &info, nullptr, buffer);
    if (result != VK_SUCCESS) {
        return Fail(error, "vkCreateBuffer", result);
    }
    VkMemoryRequirements needs{};
    Vk::vkGetBufferMemoryRequirements(c.device, *buffer, &needs);
    VkPhysicalDeviceMemoryProperties memory{};
    Vk::vkGetPhysicalDeviceMemoryProperties(c.physical, &memory);
    const VkMemoryPropertyFlags wanted =
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    u32 type = memory.memoryTypeCount;
    for (u32 i = 0; i < memory.memoryTypeCount; ++i) {
        if (((needs.memoryTypeBits >> i) & 1) != 0 &&
            (memory.memoryTypes[i].propertyFlags & wanted) == wanted) {
            type = i;
            break;
        }
    }
    if (type == memory.memoryTypeCount) {
        if (error != nullptr) {
            *error = "the graphics card offers no memory the CPU can write";
        }
        return false;
    }
    VkMemoryAllocateInfo allocate{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    allocate.allocationSize = needs.size;
    allocate.memoryTypeIndex = type;
    VkDeviceMemory block = VK_NULL_HANDLE;
    void* mapped = nullptr;
    if ((result = Vk::vkAllocateMemory(c.device, &allocate, nullptr, &block)) != VK_SUCCESS ||
        (result = Vk::vkBindBufferMemory(c.device, *buffer, block, 0)) != VK_SUCCESS ||
        (result = Vk::vkMapMemory(c.device, block, 0, VK_WHOLE_SIZE, 0, &mapped)) != VK_SUCCESS) {
        if (memory_out != nullptr) {
            *memory_out = block;
        }
        return Fail(error, "memory for CPU pictures", result);
    }
    if (memory_out != nullptr) {
        *memory_out = block;
    }
    *pixels = static_cast<u32*>(mapped);
    return true;
}

bool CreatePictureBuffer(Context& c, std::string* error) {
    return CreateHostBuffer(c, 4ull * kPictureWidth * kPictureHeight, &c.picture_buffer, nullptr, &c.picture_pixels,
                            error);
}

void FreeProgress(Context& c) {
    Vk::vkDestroyBuffer(c.device, c.progress_buffer, nullptr);
    Vk::vkFreeMemory(c.device, c.progress_memory, nullptr);
    c.progress_buffer = VK_NULL_HANDLE;
    c.progress_memory = VK_NULL_HANDLE;
    c.progress_pixels = nullptr;
    c.progress_extent = VkExtent2D{};
}

// The progress screen (ProgressWindow::Paint) at the window's size, into a buffer to copy to the
// window's image. False when that memory cannot be had.
bool PaintProgress(Context& c) {
    if (c.progress_extent.width != c.extent.width || c.progress_extent.height != c.extent.height) {
        FreeProgress(c); // PresentOne waited for the last picture: nothing reads it now
        std::string error;
        if (!CreateHostBuffer(c, 4ull * c.extent.width * c.extent.height, &c.progress_buffer, &c.progress_memory,
                              &c.progress_pixels, &error)) {
            LOG_WARN(kLog, "the progress screen: %s", error.c_str());
            FreeProgress(c);
            return false;
        }
        c.progress_extent = c.extent;
    }
    const bool red_first = c.format == VK_FORMAT_R8G8B8A8_UNORM || c.format == VK_FORMAT_R8G8B8A8_SRGB;
    ProgressWindow::Paint(c.progress_pixels, c.extent.width, c.extent.height, red_first);
    if (!c.progress_logged) {
        c.progress_logged = true;
        LOG_INFO(kLog, "the progress screen is drawn in the window (%ux%u)", c.extent.width, c.extent.height);
    }
    return true;
}

void Barrier(VkCommandBuffer commands, VkImage image, VkImageLayout from, VkImageLayout to,
             VkAccessFlags from_access, VkAccessFlags to_access, VkPipelineStageFlags from_stage,
             VkPipelineStageFlags to_stage) {
    VkImageMemoryBarrier barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    barrier.srcAccessMask = from_access;
    barrier.dstAccessMask = to_access;
    barrier.oldLayout = from;
    barrier.newLayout = to;
    barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.image = image;
    barrier.subresourceRange = VkImageSubresourceRange{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    Vk::vkCmdPipelineBarrier(commands, from_stage, to_stage, 0, 0, nullptr, 0, nullptr, 1,
                             &barrier);
}

// One picture: black over the whole window, or the CPU picture. Black, and not a colour, because
// this is what the window shows while the game starts: until 19/11/2026 it was a test colour that
// turned with the game's flips, red before the first one, which the owner took for an error
// every time the port opened. While the progress screen is up (ProgressWindow), that screen,
// drawn on the CPU. Returns false when presenting has to stop.
bool PresentOne(Context& c) {
    Vk::vkWaitForFences(c.device, 1, &c.frame_done, VK_TRUE, UINT64_MAX);
    if (!FitSwapchain(c)) {
        return true; // no images to draw into now (minimised, or a new size not made yet): next turn
    }
    u32 index = 0;
    const PFN_vkAcquireNextImageKHR acquire = c.fg_on ? c.fg_calls.acquire : Vk::vkAcquireNextImageKHR;
    VkResult result = acquire(c.device, c.swapchain, UINT64_MAX, c.image_acquired, VK_NULL_HANDLE, &index);
    if (result == VK_ERROR_OUT_OF_DATE_KHR) {
        c.out_of_date = true; // a new size: made again on the next turn
        return true;
    }
    if (result != VK_SUCCESS && result != VK_SUBOPTIMAL_KHR) {
        LOG_ERROR(kLog, "vkAcquireNextImageKHR: %s; presenting stops", Vk::ResultName(result));
        return false;
    }
    c.suboptimal = result == VK_SUBOPTIMAL_KHR;
    Vk::vkResetFences(c.device, 1, &c.frame_done);
    Vk::vkResetCommandBuffer(c.commands, 0);
    VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    Vk::vkBeginCommandBuffer(c.commands, &begin);
    AcquireSRWLockShared(&c.picture_lock);
    const bool progress = ProgressWindow::Shown() && PaintProgress(c);
    const bool picture = !progress && c.have_picture && c.extent.width == kPictureWidth &&
                         c.extent.height == kPictureHeight;
    if (picture || progress) {
        // The CPU picture goes straight into the window's image.
        Barrier(c.commands, c.images[index], VK_IMAGE_LAYOUT_UNDEFINED,
                VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0, VK_ACCESS_TRANSFER_WRITE_BIT,
                VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
        VkBufferImageCopy region{};
        region.imageSubresource = VkImageSubresourceLayers{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        region.imageExtent = VkExtent3D{c.extent.width, c.extent.height, 1};
        Vk::vkCmdCopyBufferToImage(c.commands, progress ? c.progress_buffer : c.picture_buffer, c.images[index],
                                   VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
        Barrier(c.commands, c.images[index], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, VK_ACCESS_TRANSFER_WRITE_BIT, 0,
                VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT);
    } else {
        Barrier(c.commands, c.images[index], VK_IMAGE_LAYOUT_UNDEFINED,
                VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, 0, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);
        VkRenderingAttachmentInfo attachment{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
        attachment.imageView = c.views[index];
        attachment.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        attachment.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
        attachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        attachment.clearValue.color = VkClearColorValue{{0.0f, 0.0f, 0.0f, 1.0f}};
        VkRenderingInfo rendering{VK_STRUCTURE_TYPE_RENDERING_INFO};
        rendering.renderArea = VkRect2D{{0, 0}, c.extent};
        rendering.layerCount = 1;
        rendering.colorAttachmentCount = 1;
        rendering.pColorAttachments = &attachment;
        Vk::vkCmdBeginRendering(c.commands, &rendering);
        Vk::vkCmdEndRendering(c.commands);
        Barrier(c.commands, c.images[index], VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, 0,
                VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT);
    }
    Vk::vkEndCommandBuffer(c.commands);

    const VkPipelineStageFlags wait_stage = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    submit.waitSemaphoreCount = 1;
    submit.pWaitSemaphores = &c.image_acquired;
    submit.pWaitDstStageMask = &wait_stage;
    submit.commandBufferCount = 1;
    submit.pCommandBuffers = &c.commands;
    submit.signalSemaphoreCount = 1;
    submit.pSignalSemaphores = &c.rendered[index];
    result = Vk::vkQueueSubmit(c.queue, 1, &submit, c.frame_done);
    if (result == VK_SUCCESS && picture) {
        // The copy reads the picture's memory: let it finish before the next picture may land.
        Vk::vkWaitForFences(c.device, 1, &c.frame_done, VK_TRUE, UINT64_MAX);
    }
    ReleaseSRWLockShared(&c.picture_lock);
    if (result != VK_SUCCESS) {
        LOG_ERROR(kLog, "vkQueueSubmit: %s; presenting stops", Vk::ResultName(result));
        return false;
    }
    VkPresentInfoKHR present{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
    present.waitSemaphoreCount = 1;
    present.pWaitSemaphores = &c.rendered[index];
    present.swapchainCount = 1;
    present.pSwapchains = &c.swapchain;
    present.pImageIndices = &index;
    result = c.fg_on ? c.fg_calls.present(c.queue, &present) : Vk::vkQueuePresentKHR(c.queue, &present);
    if (result == VK_ERROR_OUT_OF_DATE_KHR) {
        c.out_of_date = true; // its semaphore's wait still runs (the spec): made again on the next turn
        return true;
    }
    if (result != VK_SUCCESS && result != VK_SUBOPTIMAL_KHR) {
        LOG_ERROR(kLog, "vkQueuePresentKHR: %s; presenting stops", Vk::ResultName(result));
        return false;
    }
    c.suboptimal = c.suboptimal || result == VK_SUBOPTIMAL_KHR;
    return true;
}

// Waits until the presenter's thread is done with the queue and the swapchain: the picture it may
// be drawing now (under the lock) and the card's work for it (its fence; not for ever: if its
// submission failed, nothing signals it). It must have been told to stop first.
VkResult WaitForPresenter(Context& c) {
    AcquireSRWLockExclusive(&c.queue_lock);
    ReleaseSRWLockExclusive(&c.queue_lock);
    return Vk::vkWaitForFences(c.device, 1, &c.frame_done, VK_TRUE, 5'000'000'000ull);
}

DWORD WINAPI PresentThread(void*) {
    SetThreadDescription(GetCurrentThread(), L"presenter");
    Context& c = g_context;
    u64 presented = 0;
    u64 last_flips = ~0ull;
    u64 last_presents = 0;
    ULONGLONG last_fg_log = 0; // when the shown rate was last written to the log
    ULONGLONG last_time = 0;
    for (;;) {
        if (Window::Minimized()) {
            Sleep(100);
            continue;
        }
        const u64 flips = VideoOut::FlipCount();
        // The progress screen (ProgressWindow) is drawn here even after the renderer took the
        // window over: it shows while the renderer prepares, before the game's first frame, and
        // the renderer waits for this thread when it ends (StopProgress).
        const bool progress = ProgressWindow::Shown();
        const bool renderer_draws = c.taken_over.load(std::memory_order_acquire) && !progress;
        if (renderer_draws) {
            if (c.progress_buffer != VK_NULL_HANDLE) { // the progress screen is over: its memory back
                Vk::vkWaitForFences(c.device, 1, &c.frame_done, VK_TRUE, 5'000'000'000ull);
                FreeProgress(c);
            }
            Sleep(100); // the renderer presents; this thread only counts the game's frames
        } else {
            AcquireSRWLockExclusive(&c.queue_lock);
            const bool ok = (c.taken_over.load(std::memory_order_acquire) && !ProgressWindow::Shown()) || PresentOne(c);
            ReleaseSRWLockExclusive(&c.queue_lock);
            if (!ok) {
                return 1;
            }
            c.test_pictures.fetch_add(1, std::memory_order_relaxed);
            if (++presented == 1) {
                LOG_INFO(kLog, "first picture presented (black, while the game starts)");
            }
            // About one picture per refresh, waiting outside the lock. With MAILBOX or IMMEDIATE
            // nothing else paces this loop, and the lock was free only between two turns: the
            // game's thread could wait seconds for it in TakeOver (Windows' locks are not fair).
            // The progress screen is drawn on the CPU while every core prepares: 15 a second.
            Sleep(progress ? 66 : 15);
        }
        const ULONGLONG now = GetTickCount64();
        // Every half second, new frames or not: a game that stalls shows 0 FPS instead of its last
        // count. For the frame-rate counter (show_fps); the window's title is the game's name only
        // since 28/11/2026 (owner).
        if (now - last_time >= 500) {
            const double fps = last_flips != ~0ull && now > last_time
                                   ? static_cast<double>(flips - last_flips) * 1000.0 / static_cast<double>(now - last_time)
                                   : 0.0;
            g_game_fps.store(static_cast<u32>(fps + 0.5), std::memory_order_relaxed);
            if (c.fg_wanted) { // frame generation: the kit counts what it presented, its own pictures included
                const u64 presents = Host::Upscaler::FrameGenerationPresents();
                const double shown = presents >= last_presents && last_presents != 0 && now > last_time
                                         ? static_cast<double>(presents - last_presents) * 1000.0 /
                                               static_cast<double>(now - last_time)
                                         : 0.0;
                g_shown_fps.store(static_cast<u32>(shown + 0.5), std::memory_order_relaxed);
                last_presents = presents;
                // Every ten seconds in the log too: a report then says whether the kit made pictures.
                if (c.fg_on && shown > 0.0 && now - last_fg_log >= 10000) {
                    LOG_INFO("frame.gen", "%.0f pictures shown a second, %.0f of them the game's own", shown, fps);
                    last_fg_log = now;
                }
            }
            last_time = now;
            last_flips = flips;
        }
    }
}

} // namespace

bool Start(std::string* error) {
    Context& c = g_context;
    if (!Window::Create(Config::Get().display, kWindowWidth, kWindowHeight, &c.window, error)) {
        return false;
    }
    if (!CreateInstance(c, error) || !CreateSurface(c, error) || !PickDevice(c, error) ||
        !CreateDevice(c, error) || !CreateSwapchain(c, error) || !CreateFrameObjects(c, error) ||
        !CreatePictureBuffer(c, error)) {
        return false;
    }
    c.fg_wanted = Config::Get().frame_generation != 0;
    const HANDLE thread = CreateThread(nullptr, 0, &PresentThread, nullptr, 0, nullptr);
    if (thread == nullptr) {
        if (error != nullptr) {
            *error = "the presenter thread could not be created";
        }
        return false;
    }
    CloseHandle(thread);
    Host::Upscaler::StartFsr(c.physical, c.device, c.fsr_separate_depth_stencil);
    c.started = true;
    return true;
}

const Graphics* GetGraphics() {
    return g_context.started ? &g_context.graphics : nullptr;
}

void TakeOver() {
    Context& c = g_context;
    LARGE_INTEGER frequency, start, locked, done;
    QueryPerformanceFrequency(&frequency);
    QueryPerformanceCounter(&start);
    const u64 pictures_before = c.test_pictures.load(std::memory_order_relaxed);
    // The request first: the presenter looks at it before taking the lock and again under it,
    // so it stops after the picture it may be drawing now. Taking the lock first, as before,
    // left this thread waiting while the presenter took it again and again (a start that once
    // never ended, once 34 s).
    c.taken_over.store(true, std::memory_order_release);
    AcquireSRWLockExclusive(&c.queue_lock); // waits out a picture being drawn now, if any
    ReleaseSRWLockExclusive(&c.queue_lock);
    QueryPerformanceCounter(&locked);
    // The presenter's last picture has to be done with the queue's objects. Not for ever: if
    // its submission failed, nothing signals the fence.
    const VkResult finished = Vk::vkWaitForFences(c.device, 1, &c.frame_done, VK_TRUE, 5'000'000'000ull);
    QueryPerformanceCounter(&done);
    const auto ms = [&](const LARGE_INTEGER& from, const LARGE_INTEGER& to) {
        return static_cast<double>(to.QuadPart - from.QuadPart) * 1000.0 / static_cast<double>(frequency.QuadPart);
    };
    LOG_INFO(kLog, "the renderer takes the window over: %.1f ms waiting for the presenter (%llu test pictures "
                   "meanwhile), %.1f ms for its last picture%s",
             ms(start, locked), c.test_pictures.load(std::memory_order_relaxed) - pictures_before, ms(locked, done),
             finished == VK_SUCCESS ? "" : " (gave up waiting: its submission may have failed)");
}

void StopProgress() {
    Context& c = g_context;
    if (c.started) {
        WaitForPresenter(c);
    }
}

bool FrameGenerationWantsIdle() {
    const Context& c = g_context;
    if (!c.fg_wanted || Window::Minimized()) {
        return false;
    }
    if (!c.fg_on) { // to start, once the renderer presents on its own (no progress screen)
        return !c.fg_failed && c.started && c.taken_over.load(std::memory_order_acquire) && !ProgressWindow::Shown();
    }
    return c.fg_resize || c.out_of_date;
}

bool FrameGenerationOn() {
    return g_context.fg_on;
}

u32 ShownFps() {
    return g_context.fg_on ? g_shown_fps.load(std::memory_order_relaxed) : 0;
}

bool AcquireTarget(u64 frame, Target* out, bool idle) {
    Context& c = g_context;
    if (!c.started || Window::Minimized()) {
        return false;
    }
    if (idle && c.fg_wanted) {
        if (!c.fg_on && !c.fg_failed) {
            StartFrameGeneration(c);
        } else if (c.fg_on && (c.fg_resize || c.out_of_date)) {
            ResizeFrameGeneration(c);
        }
    }
    u32 index = 0;
    const VkSemaphore acquired = c.acquired_ring[c.acquired_next];
    // The game sets the pace. Waiting here for the monitor to give an image back held every frame
    // at the monitor's rate (10.0 ms on a 100 Hz screen, measured 25/11/2026) once the card was
    // faster than that. Now it does not wait (gpu_present_wait_us, 0 by default): a frame the monitor
    // has no room for is not shown; the semaphore stays unsignalled and is used again by the next
    // call. The frames skipped are those made faster than the monitor shows them (the intro movie,
    // loading, a scene above the monitor's rate); at 88 frames a second on a 100 Hz screen, none.
    u64 wait = Config::Get().gpu_present_wait ? UINT64_MAX : 1000ull * Config::Get().gpu_present_wait_us;
    PFN_vkAcquireNextImageKHR acquire = Vk::vkAcquireNextImageKHR;
    if (c.fg_on) {
        // Frame generation: the kit paces the pictures and gives an image back when it has room; a
        // frame left out would break its count of frames (it starts over), so this waits, up to a
        // second (then the frame is not shown, as above).
        wait = 1'000'000'000ull;
        acquire = c.fg_calls.acquire;
    }
    VkResult result = VK_ERROR_OUT_OF_DATE_KHR;
    // A window of a new size: the swapchain is made again first (FitSwapchain), and once more if
    // the surface still says it is out of date (the size changed again meanwhile).
    for (int attempt = 0; attempt < 2 && result == VK_ERROR_OUT_OF_DATE_KHR; ++attempt) {
        if (!FitSwapchain(c)) {
            return false;
        }
        result = acquire(c.device, c.swapchain, wait, acquired, VK_NULL_HANDLE, &index);
        if (result == VK_ERROR_OUT_OF_DATE_KHR) {
            c.out_of_date = true;
        }
    }
    if (result == VK_ERROR_OUT_OF_DATE_KHR) {
        return false; // this frame is not shown; the next one tries again
    }
    if (result == VK_NOT_READY || result == VK_TIMEOUT) {
        using namespace std::chrono;
        const auto now_us = duration_cast<microseconds>(steady_clock::now().time_since_epoch()).count();
        if (const u64 elapsed = c.targets_skipped.Record(frame, static_cast<u64>(now_us)); elapsed != 0) {
            LOG_WARN(kLog, "no window image has been free for %.1f seconds while frames are being made (frame %llu)",
                     static_cast<double>(elapsed) / 1'000'000.0, frame);
        }
        return false;
    }
    if (result != VK_SUCCESS && result != VK_SUBOPTIMAL_KHR) {
        LOG_ERROR(kLog, "vkAcquireNextImageKHR: %s", Vk::ResultName(result));
        return false;
    }
    c.suboptimal = result == VK_SUBOPTIMAL_KHR;
    c.acquired_next = (c.acquired_next + 1) % static_cast<u32>(std::size(c.acquired_ring));
    out->image = c.images[index];
    out->view = c.views[index];
    out->format = c.format;
    out->extent = c.extent;
    out->index = index;
    out->acquired = acquired;
    out->rendered = c.rendered[index];
    out->swapchain = c.swapchain;
    // The copy of the game's picture into this image keeps the picture's 16:9 (gpu/present_blit.h).
    Gpu::MarkWindowImage(out->image, out->view);
    return true;
}

u32 GameFps() { return g_game_fps.load(std::memory_order_relaxed); }

u64 TargetsSkipped() { return g_context.targets_skipped.Total(); }
u64 LongestTargetSkip() { return g_context.targets_skipped.Longest(); }

bool PresentTarget(const Target& target) {
    Context& c = g_context;
    VkPresentInfoKHR present{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
    present.waitSemaphoreCount = 1;
    present.pWaitSemaphores = &target.rendered;
    present.swapchainCount = 1;
    present.pSwapchains = &target.swapchain;
    present.pImageIndices = &target.index;
    const VkResult result =
        c.fg_on ? c.fg_calls.present(c.queue, &present) : Vk::vkQueuePresentKHR(c.queue, &present);
    if (result == VK_ERROR_OUT_OF_DATE_KHR) {
        c.out_of_date = true; // the window changed size: the next AcquireTarget makes the swapchain again
        return true;
    }
    if (result != VK_SUCCESS && result != VK_SUBOPTIMAL_KHR) {
        LOG_ERROR(kLog, "vkQueuePresentKHR: %s", Vk::ResultName(result));
        return false;
    }
    c.suboptimal = c.suboptimal || result == VK_SUBOPTIMAL_KHR;
    return true;
}

void SetStatus(const wchar_t* text) {
    Context& c = g_context;
    AcquireSRWLockExclusive(&c.status_lock);
    const bool changed = std::wcsncmp(c.status, text, std::size(c.status) - 1) != 0;
    std::wcsncpy(c.status, text, std::size(c.status) - 1);
    c.status[std::size(c.status) - 1] = 0;
    ReleaseSRWLockExclusive(&c.status_lock);
    if (changed) { // was in the window's title until 28/11/2026
        LOG_INFO(kLog, "the window shows: %ls", text);
    }
}

void ShowPicture(const u32* pixels) {
    Context& c = g_context;
    if (!c.started || c.picture_pixels == nullptr || pixels == nullptr) {
        return;
    }
    AcquireSRWLockExclusive(&c.picture_lock);
    std::memcpy(c.picture_pixels, pixels, 4ull * kPictureWidth * kPictureHeight);
    c.have_picture = true;
    ReleaseSRWLockExclusive(&c.picture_lock);
}

} // namespace Host::Presenter
