// SPDX-License-Identifier: MIT
#include "ssn_fsr.h"

#include <cstdio>
#include <cstring>
#include <cwchar>
#include <windows.h>

#include <array>
#include <atomic>
#include <cstdarg>
#include <iterator>
#include <tuple>
#include <type_traits>

#include <ffx_api/ffx_api_loader.h>
#include <ffx_api/ffx_framegeneration.h>
#include <ffx_api/ffx_upscale.h>
#include <ffx_api/vk/ffx_api_vk.h>

namespace {

HMODULE g_module = nullptr;
SsnFsrDevice g_device{};
ffxFunctions g_functions{};
ffxContext g_context = nullptr;
SsnFsrContext g_sizes{};
void (*g_log)(const char* line) = nullptr; // the upscaler's or frame generation's, whichever started last
PFN_vkGetDeviceProcAddr g_get_device_proc = nullptr; // the same device for both

void Report(const char* operation, unsigned long result) {
    if (g_log != nullptr) {
        char line[160];
        std::snprintf(line, sizeof(line), "%s failed (code %lu)", operation, result);
        g_log(line);
    }
}

void DestroyContext() {
    if (g_context != nullptr) {
        g_functions.DestroyContext(&g_context, nullptr);
        g_context = nullptr;
    }
}

// A message of the kit (ffxConfigureDescGlobalDebug1), in plain characters for the log.
void OnKitMessage(uint32_t type, const wchar_t* message) {
    if (g_log == nullptr || message == nullptr) {
        return;
    }
    char line[512];
    std::snprintf(line, sizeof(line), "AMD's kit (%s): %ls", type == FFX_API_MESSAGE_TYPE_ERROR ? "error" : "warning",
                  message);
    g_log(line);
}

// Which Vulkan call of the kit's failed. The kit's swapchain calls Vulkan through vulkan-1.dll's
// exports (not the device functions it is given) and says only "runtime error" when it refuses,
// with no message. Every import of the kit's from vulkan-1.dll is pointed at a stand-in of the same
// type: it logs a failed result always, and every call (with the answers that matter) while the kit
// makes its swapchain (g_trace).
std::atomic<bool> g_trace{false};

#define SSN_KIT_IMPORTS(X)                                                                                         \
    X(vkCreateDescriptorSetLayout) X(vkDestroyPipelineLayout) X(vkCreatePipelineLayout) X(vkCreateRenderPass)      \
    X(vkCreateShaderModule) X(vkCreateGraphicsPipelines) X(vkDestroyShaderModule) X(vkDestroyImageView)            \
    X(vkCreateImageView) X(vkDestroyRenderPass) X(vkCmdBindPipeline) X(vkCreateCommandPool)                        \
    X(vkDestroyFramebuffer) X(vkDestroyCommandPool) X(vkDestroyDescriptorSetLayout) X(vkResetCommandPool)          \
    X(vkAllocateCommandBuffers) X(vkCreateDescriptorPool) X(vkBeginCommandBuffer) X(vkEndCommandBuffer)            \
    X(vkResetCommandBuffer) X(vkCmdCopyImage) X(vkDestroyDescriptorPool) X(vkCmdPipelineBarrier)                   \
    X(vkAllocateDescriptorSets) X(vkGetSemaphoreCounterValue) X(vkFreeDescriptorSets) X(vkUpdateDescriptorSets)    \
    X(vkWaitSemaphores) X(vkGetPhysicalDeviceSurfaceSupportKHR) X(vkCreateSwapchainKHR)                           \
    X(vkGetSwapchainImagesKHR) X(vkAcquireNextImageKHR) X(vkQueuePresentKHR) X(vkQueueSubmit)                      \
    X(vkGetPhysicalDeviceFeatures) X(vkCmdPushConstants) X(vkCmdEndRenderPass) X(vkCmdBeginRenderPass)             \
    X(vkCmdDraw) X(vkCmdBindDescriptorSets) X(vkCmdSetScissor) X(vkFreeCommandBuffers) X(vkCreateFramebuffer)      \
    X(vkDestroyPipeline) X(vkCmdSetViewport) X(vkDestroyImage) X(vkCreateImage) X(vkDestroySemaphore)              \
    X(vkCreateSemaphore) X(vkGetImageMemoryRequirements) X(vkBindImageMemory) X(vkFreeMemory) X(vkAllocateMemory)  \
    X(vkDeviceWaitIdle) X(vkQueueWaitIdle) X(vkGetPhysicalDeviceQueueFamilyProperties)                             \
    X(vkGetPhysicalDeviceProperties2) X(vkGetPhysicalDeviceFeatures2) X(vkCreateBuffer)                            \
    X(vkEnumerateDeviceExtensionProperties) X(vkGetDeviceProcAddr) X(vkGetPhysicalDeviceMemoryProperties)          \
    X(vkGetPhysicalDeviceProperties) X(vkDestroySwapchainKHR)

enum class KitImport : size_t {
#define SSN_KIT_ENUM(name) name,
    SSN_KIT_IMPORTS(SSN_KIT_ENUM)
#undef SSN_KIT_ENUM
        count
};

constexpr const char* kKitImportNames[] = {
#define SSN_KIT_NAME(name) #name,
    SSN_KIT_IMPORTS(SSN_KIT_NAME)
#undef SSN_KIT_NAME
};

void* g_kit_real[static_cast<size_t>(KitImport::count)] = {};

void KitLine(const char* format, ...) {
    if (g_log == nullptr) {
        return;
    }
    char line[512];
    va_list args;
    va_start(args, format);
    std::vsnprintf(line, sizeof(line), format, args);
    va_end(args);
    g_log(line);
}

// The structures the kit chains on a query: what it asks the card about.
void KitChain(const char* what, const void* next) {
    for (auto* link = static_cast<const VkBaseOutStructure*>(next); link != nullptr; link = link->pNext) {
        KitLine("AMD's kit: %s asks about structure type %d", what, static_cast<int>(link->sType));
    }
}

// The answers that matter, for the calls that give them.
template <KitImport I, typename... A>
void KitDetails(A... values) {
    const auto args = std::forward_as_tuple(values...);
    if constexpr (I == KitImport::vkGetPhysicalDeviceProperties) {
        const VkPhysicalDeviceProperties* p = std::get<1>(args);
        KitLine("AMD's kit: the card is %s, vendor 0x%x, Vulkan %u.%u.%u, driver 0x%x", p->deviceName, p->vendorID,
                VK_API_VERSION_MAJOR(p->apiVersion), VK_API_VERSION_MINOR(p->apiVersion),
                VK_API_VERSION_PATCH(p->apiVersion), p->driverVersion);
    } else if constexpr (I == KitImport::vkGetPhysicalDeviceProperties2) {
        const VkPhysicalDeviceProperties2* p = std::get<1>(args);
        KitLine("AMD's kit: the card is %s, vendor 0x%x, Vulkan %u.%u.%u", p->properties.deviceName,
                p->properties.vendorID, VK_API_VERSION_MAJOR(p->properties.apiVersion),
                VK_API_VERSION_MINOR(p->properties.apiVersion), VK_API_VERSION_PATCH(p->properties.apiVersion));
        KitChain("vkGetPhysicalDeviceProperties2", p->pNext);
    } else if constexpr (I == KitImport::vkGetPhysicalDeviceFeatures2) {
        KitChain("vkGetPhysicalDeviceFeatures2", std::get<1>(args)->pNext);
    } else if constexpr (I == KitImport::vkGetPhysicalDeviceQueueFamilyProperties) {
        const uint32_t* count = std::get<1>(args);
        const VkQueueFamilyProperties* families = std::get<2>(args);
        for (uint32_t i = 0; families != nullptr && i < *count; ++i) {
            KitLine("AMD's kit: queue family %u has %u queues, flags 0x%x", i, families[i].queueCount,
                    families[i].queueFlags);
        }
    } else if constexpr (I == KitImport::vkGetPhysicalDeviceSurfaceSupportKHR) {
        KitLine("AMD's kit: family %u %s", std::get<1>(args), *std::get<3>(args) ? "can present" : "cannot present");
    } else if constexpr (I == KitImport::vkEnumerateDeviceExtensionProperties) {
        KitLine("AMD's kit: %u device extensions", *std::get<2>(args));
    } else if constexpr (I == KitImport::vkCreateSwapchainKHR) {
        const VkSwapchainCreateInfoKHR* c = std::get<1>(args);
        KitLine("AMD's kit asks for a swapchain of %u images of %ux%u, format %d, usage 0x%x, present mode %d, "
                "sharing %d, next %p",
                c->minImageCount, c->imageExtent.width, c->imageExtent.height, static_cast<int>(c->imageFormat),
                c->imageUsage, static_cast<int>(c->presentMode), static_cast<int>(c->imageSharingMode), c->pNext);
    }
}

template <KitImport I, typename Pfn>
struct KitStandIn;

template <KitImport I, typename R, typename... A>
struct KitStandIn<I, R(VKAPI_PTR*)(A...)> {
    static R VKAPI_CALL Call(A... args) {
        const auto real = reinterpret_cast<R(VKAPI_PTR*)(A...)>(g_kit_real[static_cast<size_t>(I)]);
        const char* name = kKitImportNames[static_cast<size_t>(I)];
        const bool trace = g_trace.load(std::memory_order_relaxed);
        if constexpr (std::is_void_v<R>) {
            real(args...);
            if (trace) {
                KitLine("AMD's kit called %s", name);
                KitDetails<I>(args...);
            }
        } else if constexpr (std::is_same_v<R, VkResult>) {
            const VkResult result = real(args...);
            if (trace || result < 0) {
                KitLine("AMD's kit called %s: result %d", name, static_cast<int>(result));
            }
            if constexpr (I == KitImport::vkAllocateCommandBuffers) {
                // Always (the kit makes few): tells the kit's command buffers in validation messages
                // from the port's.
                const auto all = std::forward_as_tuple(args...);
                const VkCommandBufferAllocateInfo* info = std::get<1>(all);
                for (uint32_t i = 0; result == VK_SUCCESS && i < info->commandBufferCount; ++i) {
                    KitLine("AMD's kit made command buffer %p", static_cast<void*>(std::get<2>(all)[i]));
                }
            }
            if (trace) {
                KitDetails<I>(args...);
            }
            return result;
        } else { // vkGetDeviceProcAddr
            const R result = real(args...);
            if (trace) {
                KitLine("AMD's kit called %s for %s: %s", name, std::get<1>(std::forward_as_tuple(args...)),
                        result != nullptr ? "found" : "MISSING");
            }
            return result;
        }
    }
};

struct KitHook {
    const char* name;
    void* stand_in;
};

const KitHook kKitHooks[] = {
#define SSN_KIT_HOOK(name) {#name, reinterpret_cast<void*>(&KitStandIn<KitImport::name, PFN_##name>::Call)},
    SSN_KIT_IMPORTS(SSN_KIT_HOOK)
#undef SSN_KIT_HOOK
};

// Points the kit's imports from vulkan-1.dll at the stand-ins above (once, right after loading it).
void HookKitImports(HMODULE kit) {
    auto* base = reinterpret_cast<BYTE*>(kit);
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(base + dos->e_lfanew);
    const IMAGE_DATA_DIRECTORY& imports = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    if (imports.VirtualAddress == 0) {
        return;
    }
    size_t hooked = 0;
    for (auto* module = reinterpret_cast<const IMAGE_IMPORT_DESCRIPTOR*>(base + imports.VirtualAddress);
         module->Name != 0; ++module) {
        if (_stricmp(reinterpret_cast<const char*>(base + module->Name), "vulkan-1.dll") != 0) {
            continue;
        }
        const auto* names = reinterpret_cast<const IMAGE_THUNK_DATA*>(
            base + (module->OriginalFirstThunk != 0 ? module->OriginalFirstThunk : module->FirstThunk));
        auto* slots = reinterpret_cast<IMAGE_THUNK_DATA*>(base + module->FirstThunk);
        for (; names->u1.AddressOfData != 0; ++names, ++slots) {
            if (IMAGE_SNAP_BY_ORDINAL(names->u1.Ordinal)) {
                continue;
            }
            const char* name = reinterpret_cast<const IMAGE_IMPORT_BY_NAME*>(base + names->u1.AddressOfData)->Name;
            bool known = false;
            for (size_t i = 0; i < std::size(kKitHooks); ++i) {
                if (std::strcmp(name, kKitHooks[i].name) != 0) {
                    continue;
                }
                known = true;
                DWORD protection = 0;
                if (VirtualProtect(&slots->u1.Function, sizeof(slots->u1.Function), PAGE_READWRITE, &protection)) {
                    g_kit_real[i] = reinterpret_cast<void*>(slots->u1.Function);
                    slots->u1.Function = reinterpret_cast<ULONG_PTR>(kKitHooks[i].stand_in);
                    VirtualProtect(&slots->u1.Function, sizeof(slots->u1.Function), protection, &protection);
                    ++hooked;
                }
                break;
            }
            if (!known) {
                KitLine("AMD's kit imports %s, which is not watched", name);
            }
        }
    }
    KitLine("AMD's kit: %zu of its Vulkan imports watched", hooked);
}

// AMD's runtime, beside this bridge, loaded once.
bool LoadRuntime() {
    if (g_module == nullptr) {
        HMODULE bridge = nullptr;
        if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                                   GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                               reinterpret_cast<LPCWSTR>(&g_module), &bridge)) {
            return false;
        }
        wchar_t path[MAX_PATH]{};
        const DWORD length = GetModuleFileNameW(bridge, path, MAX_PATH);
        if (length == 0 || length >= MAX_PATH) {
            return false;
        }
        wchar_t* name = wcsrchr(path, L'\\');
        if (name == nullptr || wcscpy_s(name + 1, MAX_PATH - (name + 1 - path), L"amd_fidelityfx_vk.dll") != 0) {
            return false;
        }
        g_module = LoadLibraryExW(path, nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
        if (g_module == nullptr) {
            Report("loading amd_fidelityfx_vk.dll", GetLastError());
            return false;
        }
        HookKitImports(g_module);
        ffxLoadFunctions(&g_functions, g_module);
        // The kit's own messages (why it refuses something) go to the port's log.
        if (g_functions.Configure != nullptr) {
            ffxConfigureDescGlobalDebug1 debug{};
            debug.header.type = FFX_API_CONFIGURE_DESC_TYPE_GLOBALDEBUG1;
            debug.fpMessage = &OnKitMessage;
            debug.debugLevel = FFX_API_CONFIGURE_GLOBALDEBUG_LEVEL_VERBOSE;
            g_functions.Configure(nullptr, &debug.header);
        }
    }
    return g_functions.CreateContext != nullptr && g_functions.DestroyContext != nullptr &&
           g_functions.Dispatch != nullptr;
}

int Start(const SsnFsrDevice* device) {
    g_device = *device;
    g_log = device->log;
    g_get_device_proc = device->get_device_proc;
    return LoadRuntime() ? 1 : 0;
}

VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL GetDeviceProc(VkDevice device, const char* name) {
    // The v1.1.4 backend asks for the KHR spelling even on a Vulkan 1.3 device.
    // The core command is available without enabling the old extension name.
    if (std::strcmp(name, "vkGetBufferMemoryRequirements2KHR") == 0) {
        name = "vkGetBufferMemoryRequirements2";
    }
    return g_get_device_proc(device, name);
}

int Prepare(const SsnFsrContext* context) {
    DestroyContext();
    g_sizes = *context;
    ffxCreateBackendVKDesc backend{};
    backend.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_BACKEND_VK;
    backend.vkDevice = g_device.device;
    backend.vkPhysicalDevice = g_device.physical;
    backend.vkDeviceProcAddr = &GetDeviceProc;

    ffxCreateContextDescUpscale desc{};
    desc.header = {FFX_API_CREATE_CONTEXT_DESC_TYPE_UPSCALE, &backend.header};
    desc.maxRenderSize = {context->render_width, context->render_height};
    desc.maxUpscaleSize = {context->output_width, context->output_height};
    desc.flags = FFX_UPSCALE_ENABLE_AUTO_EXPOSURE;
    if (context->depth_inverted) {
        desc.flags |= FFX_UPSCALE_ENABLE_DEPTH_INVERTED;
    }
    if (context->depth_infinite) {
        desc.flags |= FFX_UPSCALE_ENABLE_DEPTH_INFINITE;
    }
    ffxContext created = nullptr;
    const auto result = g_functions.CreateContext(&created, &desc.header, nullptr);
    if (result != FFX_API_RETURN_OK) {
        Report("creating the FSR upscaler", result);
        return 0;
    }
    g_context = created;
    return 1;
}

FfxApiResource Resource(const SsnFsrImage& image, bool output = false) {
    VkImageCreateInfo info{};
    info.imageType = VK_IMAGE_TYPE_2D;
    info.format = image.format;
    info.extent = {image.width, image.height, 1};
    info.mipLevels = image.levels;
    info.arrayLayers = 1;
    info.usage = output ? VK_IMAGE_USAGE_STORAGE_BIT : VK_IMAGE_USAGE_SAMPLED_BIT;
    const auto desc = ffxApiGetImageResourceDescriptionVK(image.image, info, 0);
    return ffxApiGetResourceVK(reinterpret_cast<void*>(image.image), desc,
                              output ? FFX_API_RESOURCE_STATE_UNORDERED_ACCESS : FFX_API_RESOURCE_STATE_COMPUTE_READ);
}

int Evaluate(const SsnFsrFrame* frame) {
    if (g_context == nullptr) {
        return 0;
    }
    ffxDispatchDescUpscale desc{};
    desc.header.type = FFX_API_DISPATCH_DESC_TYPE_UPSCALE;
    desc.commandList = frame->commands;
    desc.color = Resource(frame->colour);
    desc.depth = Resource(frame->depth);
    desc.motionVectors = Resource(frame->motion);
    desc.output = Resource(frame->output, true);
    if (!desc.color.description.format || !desc.depth.description.format ||
        !desc.motionVectors.description.format || !desc.output.description.format) {
        return 0;
    }
    desc.jitterOffset = {frame->jitter_x, frame->jitter_y};
    desc.motionVectorScale = {frame->motion_scale_x, frame->motion_scale_y};
    desc.renderSize = {g_sizes.render_width, g_sizes.render_height};
    desc.upscaleSize = {g_sizes.output_width, g_sizes.output_height};
    desc.frameTimeDelta = frame->frame_time_ms;
    desc.preExposure = 1.0f;
    desc.reset = frame->reset != 0;
    desc.cameraNear = frame->near_plane;
    desc.cameraFar = frame->far_plane;
    desc.cameraFovAngleVertical = frame->vertical_fov;
    desc.viewSpaceToMetersFactor = frame->view_space_to_meters;
    const auto result = g_functions.Dispatch(&g_context, &desc.header);
    static bool reported = false;
    if (result != FFX_API_RETURN_OK && !reported) {
        Report("dispatching FSR", result);
    }
    reported = result != FFX_API_RETURN_OK;
    return !reported;
}

const SsnFsrApi kApi{SSN_FSR_INTERFACE_VERSION, Start, Prepare, Evaluate, DestroyContext};

// Frame generation. Two contexts: the kit's swapchain (it presents the port's pictures and the ones
// it makes, from threads of its own) and frame generation itself (it reads each frame's depth and
// motion, and makes the picture between two of the port's).
SsnFsrFgStart g_fg{};
ffxContext g_swapchain_context = nullptr;
ffxContext g_fg_context = nullptr;
VkSwapchainKHR g_swapchain = VK_NULL_HANDLE;
ffxQueryDescSwapchainReplacementFunctionsVK g_replacements{};
// Keep recent resets by frame ID. The kit's callback can read one while the port prepares another.
// Store ID + 1 so an untouched slot is distinct from frame zero.
std::array<std::atomic<uint64_t>, 64> g_reset_frames{};

// Called by the kit (on its thread) when it makes a picture: the frame's own dispatch, told to start
// over on a frame the port marked.
ffxReturnCode_t Generate(ffxDispatchDescFrameGeneration* params, void*) {
    const auto& slot = g_reset_frames[params->frameID % g_reset_frames.size()];
    if (params->frameID + 1 == slot.load(std::memory_order_acquire)) {
        params->reset = true;
    }
    return g_functions.Dispatch(&g_fg_context, &params->header);
}

void DestroyFgContext() {
    if (g_fg_context != nullptr) {
        g_functions.DestroyContext(&g_fg_context, nullptr);
        g_fg_context = nullptr;
    }
}

// The frame generation context for pictures of the swapchain's size and format.
bool CreateFgContext(const VkSwapchainCreateInfoKHR& info) {
    ffxCreateBackendVKDesc backend{};
    backend.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_BACKEND_VK;
    backend.vkDevice = g_fg.device;
    backend.vkPhysicalDevice = g_fg.physical;
    backend.vkDeviceProcAddr = &GetDeviceProc;
    ffxCreateContextDescFrameGeneration desc{};
    desc.header = {FFX_API_CREATE_CONTEXT_DESC_TYPE_FRAMEGENERATION, &backend.header};
    desc.flags = FFX_FRAMEGENERATION_ENABLE_DEPTH_INVERTED; // the game's depth: the sky is 0
    desc.displaySize = {info.imageExtent.width, info.imageExtent.height};
    desc.maxRenderSize = {g_fg.max_render_width, g_fg.max_render_height};
    desc.backBufferFormat = ffxApiGetSurfaceFormatVK(info.imageFormat);
    const auto result = g_functions.CreateContext(&g_fg_context, &desc.header, nullptr);
    if (result != FFX_API_RETURN_OK) {
        g_fg_context = nullptr;
        Report("creating the frame generation context", result);
        return false;
    }
    return true;
}

// The swapchain the kit made, its images and its stand-in functions, for the port.
bool Describe(SsnFsrSwapchain* out) {
    g_replacements = {};
    g_replacements.header.type = FFX_API_QUERY_DESC_TYPE_FGSWAPCHAIN_FUNCTIONS_VK;
    const auto result = g_functions.Query(&g_swapchain_context, &g_replacements.header);
    if (result != FFX_API_RETURN_OK || g_replacements.pOutGetSwapchainImagesKHR == nullptr ||
        g_replacements.pOutAcquireNextImageKHR == nullptr || g_replacements.pOutQueuePresentKHR == nullptr ||
        g_replacements.pOutCreateSwapchainFFXAPI == nullptr || g_replacements.pOutDestroySwapchainFFXAPI == nullptr) {
        Report("asking for the frame generation swapchain's functions", result);
        return false;
    }
    out->swapchain = g_swapchain;
    out->get_images = g_replacements.pOutGetSwapchainImagesKHR;
    out->acquire = g_replacements.pOutAcquireNextImageKHR;
    out->present = g_replacements.pOutQueuePresentKHR;
    return true;
}

int FgStart(const SsnFsrFgStart* start, SsnFsrSwapchain* out) {
    g_fg = *start;
    g_log = start->log;
    g_get_device_proc = start->get_device_proc;
    if (!LoadRuntime() || g_functions.Configure == nullptr || g_functions.Query == nullptr) {
        return 0;
    }
    const VkQueue* kit = start->kit_queues;
    if (g_swapchain_context != nullptr || kit[0] == kit[1] || kit[1] == kit[2] || kit[0] == kit[2]) {
        return 0;
    }
    ffxCreateContextDescFrameGenerationSwapChainVK desc{};
    desc.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_FGSWAPCHAIN_VK;
    desc.physicalDevice = start->physical;
    desc.device = start->device;
    VkSwapchainKHR swapchain = VK_NULL_HANDLE; // the window has none now: the port destroyed its own
    desc.swapchain = &swapchain;
    desc.allocator = nullptr;
    desc.createInfo = start->create_info;
    desc.createInfo.oldSwapchain = VK_NULL_HANDLE;
    // The port's queue only from the port's own calls (it presents there). The kit's threads have a
    // queue each: with one queue shared by the three the kit refused (code 3, before it made any
    // swapchain) on the card test of 05/12/2026, in every present mode.
    desc.gameQueue = {start->game_queue, start->queue_family, nullptr};
    desc.asyncComputeQueue = {kit[0], start->queue_family, nullptr};
    desc.presentQueue = {kit[1], start->queue_family, nullptr};
    desc.imageAcquireQueue = {kit[2], start->queue_family, nullptr};
    KitLine("AMD's kit is given queues %p (game), %p (async compute), %p (present), %p (image acquire), family %u",
            static_cast<void*>(desc.gameQueue.queue), static_cast<void*>(desc.asyncComputeQueue.queue),
            static_cast<void*>(desc.presentQueue.queue), static_cast<void*>(desc.imageAcquireQueue.queue),
            start->queue_family);
    // The versions of the swapchain the runtime offers (the newest is taken when none is named).
    uint64_t version_count = 8;
    uint64_t version_ids[8]{};
    const char* version_names[8]{};
    ffxQueryDescGetVersions versions{};
    versions.header.type = FFX_API_QUERY_DESC_TYPE_GET_VERSIONS;
    versions.createDescType = FFX_API_CREATE_CONTEXT_DESC_TYPE_FGSWAPCHAIN_VK;
    versions.outputCount = &version_count;
    versions.versionIds = version_ids;
    versions.versionNames = version_names;
    const auto queried = g_functions.Query(nullptr, &versions.header);
    for (uint64_t i = 0; queried == FFX_API_RETURN_OK && i < version_count && i < 8; ++i) {
        KitLine("AMD's kit offers frame generation swapchain version 0x%llx (%s)",
                static_cast<unsigned long long>(version_ids[i]), version_names[i] != nullptr ? version_names[i] : "?");
    }
    if (queried != FFX_API_RETURN_OK) {
        Report("asking for the frame generation swapchain's versions", queried);
    }
    g_trace.store(true, std::memory_order_relaxed);
    auto result = g_functions.CreateContext(&g_swapchain_context, &desc.header, nullptr);
    g_trace.store(false, std::memory_order_relaxed);
    if (result != FFX_API_RETURN_OK || swapchain == VK_NULL_HANDLE) {
        Report("creating the frame generation swapchain", result);
        if (g_swapchain_context != nullptr) {
            g_functions.DestroyContext(&g_swapchain_context, nullptr);
            g_swapchain_context = nullptr;
        }
        return 0;
    }
    g_swapchain = swapchain;
    if (!Describe(out) || !CreateFgContext(start->create_info)) {
        // The swapchain context takes its swapchain with it: the port makes its own again.
        DestroyFgContext();
        g_functions.DestroyContext(&g_swapchain_context, nullptr);
        g_swapchain_context = nullptr;
        g_swapchain = VK_NULL_HANDLE;
        return 0;
    }
    return 1;
}

void FgWait() {
    if (g_swapchain_context == nullptr) {
        return;
    }
    ffxDispatchDescFrameGenerationSwapChainWaitForPresentsVK wait{};
    wait.header.type = FFX_API_DISPATCH_DESC_TYPE_FGSWAPCHAIN_WAIT_FOR_PRESENTS_VK;
    const auto result = g_functions.Dispatch(&g_swapchain_context, &wait.header);
    if (result != FFX_API_RETURN_OK) {
        Report("waiting for the frame generation swapchain's pictures", result);
    }
}

int FgResize(const VkSwapchainCreateInfoKHR* info, SsnFsrSwapchain* out) {
    if (g_swapchain_context == nullptr) {
        return 0;
    }
    DestroyFgContext();
    // The kit's own stand-ins for destroying and making the swapchain, with its context kept
    // (ffx_api_vk.h: "can be called when swapchain is recreated but swapchain context isn't").
    if (g_swapchain != VK_NULL_HANDLE) {
        g_replacements.pOutDestroySwapchainFFXAPI(g_fg.device, g_swapchain, nullptr, g_swapchain_context);
        g_swapchain = VK_NULL_HANDLE;
    }
    VkSwapchainCreateInfoKHR made = *info;
    made.oldSwapchain = VK_NULL_HANDLE;
    VkSwapchainKHR swapchain = VK_NULL_HANDLE;
    const VkResult result =
        g_replacements.pOutCreateSwapchainFFXAPI(g_fg.device, &made, nullptr, &swapchain, g_swapchain_context);
    if (result != VK_SUCCESS || swapchain == VK_NULL_HANDLE) {
        Report("making the frame generation swapchain again", static_cast<unsigned long>(result));
        return 0;
    }
    g_swapchain = swapchain;
    return Describe(out) && CreateFgContext(made) ? 1 : 0;
}

int FgPrepareWithCamera(const SsnFsrFgPrepare* prepare, const SsnFsrFgCameraInfo* camera) {
    if (g_fg_context == nullptr) {
        return 0;
    }
    ffxDispatchDescFrameGenerationPrepare desc{};
    desc.header.type = FFX_API_DISPATCH_DESC_TYPE_FRAMEGENERATION_PREPARE;
    ffxDispatchDescFrameGenerationPrepareCameraInfo camera_info{};
    if (camera != nullptr) {
        camera_info.header.type = FFX_API_DISPATCH_DESC_TYPE_FRAMEGENERATION_PREPARE_CAMERAINFO;
        for (unsigned i = 0; i < 3; ++i) {
            camera_info.cameraPosition[i] = camera->position[i];
            camera_info.cameraUp[i] = camera->up[i];
            camera_info.cameraRight[i] = camera->right[i];
            camera_info.cameraForward[i] = camera->forward[i];
        }
        desc.header.pNext = &camera_info.header;
    }
    desc.frameID = prepare->frame_id;
    desc.flags = 0;
    desc.commandList = prepare->commands;
    desc.renderSize = {prepare->render_width, prepare->render_height};
    desc.jitterOffset = {prepare->jitter_x, prepare->jitter_y};
    desc.motionVectorScale = {prepare->motion_scale_x, prepare->motion_scale_y};
    desc.frameTimeDelta = prepare->frame_time_ms;
    desc.cameraNear = prepare->near_plane;
    desc.cameraFar = prepare->far_plane;
    desc.cameraFovAngleVertical = prepare->vertical_fov;
    desc.viewSpaceToMetersFactor = prepare->view_space_to_meters;
    desc.depth = Resource(prepare->depth);
    desc.motionVectors = Resource(prepare->motion);
    if (!desc.depth.description.format || !desc.motionVectors.description.format) {
        return 0;
    }
    const auto result = g_functions.Dispatch(&g_fg_context, &desc.header);
    if (result == FFX_API_RETURN_OK) {
        auto& slot = g_reset_frames[prepare->frame_id % g_reset_frames.size()];
        slot.store(prepare->reset ? prepare->frame_id + 1 : 0, std::memory_order_release);
    }
    static bool reported = false;
    if (result != FFX_API_RETURN_OK && !reported) {
        Report("preparing frame generation", result);
    }
    reported = result != FFX_API_RETURN_OK;
    return !reported;
}

int FgPrepare(const SsnFsrFgPrepare* prepare) {
    return FgPrepareWithCamera(prepare, nullptr);
}

int FgFrame(const SsnFsrFgFrame* frame) {
    if (g_fg_context == nullptr) {
        return 0;
    }
    ffxConfigureDescFrameGeneration desc{};
    desc.header.type = FFX_API_CONFIGURE_DESC_TYPE_FRAMEGENERATION;
    desc.swapChain = reinterpret_cast<void*>(g_swapchain);
    desc.presentCallback = nullptr; // the kit's own composition
    desc.presentCallbackUserContext = nullptr;
    desc.frameGenerationCallback = &Generate;
    desc.frameGenerationCallbackUserContext = nullptr;
    desc.frameGenerationEnabled = frame->generate != 0;
    desc.allowAsyncWorkloads = false;
    if (frame->hudless.image != VK_NULL_HANDLE) {
        desc.HUDLessColor = Resource(frame->hudless);
    }
    desc.flags = 0;
    desc.onlyPresentGenerated = false;
    desc.generationRect = {frame->rect_x, frame->rect_y, frame->rect_width, frame->rect_height};
    desc.frameID = frame->frame_id;
    const auto result = g_functions.Configure(&g_fg_context, &desc.header);
    static bool reported = false;
    if (result != FFX_API_RETURN_OK && !reported) {
        Report("configuring frame generation", result);
    }
    reported = result != FFX_API_RETURN_OK;
    return !reported;
}

uint64_t FgPresents() {
    return g_swapchain != VK_NULL_HANDLE && g_replacements.pOutGetLastPresentCountFFXAPI != nullptr
               ? g_replacements.pOutGetLastPresentCountFFXAPI(g_swapchain)
               : 0;
}

const SsnFsrFgApi kFgApi{SSN_FSR_FG_INTERFACE_VERSION, FgStart, FgWait, FgResize, FgPrepare, FgFrame, FgPresents};
const SsnFsrFgApi kCameraFgApi{SSN_FSR_FG_CAMERA_INTERFACE_VERSION, FgStart, FgWait, FgResize, FgPrepare, FgFrame,
                             FgPresents, FgPrepareWithCamera};

} // namespace

extern "C" __declspec(dllexport) const SsnFsrApi* SsnFsrGetApi(uint32_t version) {
    return version == SSN_FSR_INTERFACE_VERSION ? &kApi : nullptr;
}

extern "C" __declspec(dllexport) const SsnFsrFgApi* SsnFsrGetFrameGenerationApi(uint32_t version) {
    if (version == SSN_FSR_FG_CAMERA_INTERFACE_VERSION) {
        return &kCameraFgApi;
    }
    return version == SSN_FSR_FG_INTERFACE_VERSION ? &kFgApi : nullptr;
}
