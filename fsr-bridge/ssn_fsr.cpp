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

// AMD's FSR SDK 2.4.0 (include folders api, upscalers and framegeneration of Kits\FidelityFX).
#include <ffx_api_loader.h>
#include <ffx_framegeneration.h>
#include <ffx_upscale.h>
#include <vk/ffx_api_framegeneration_vk.h>
#include <vk/ffx_api_vk.h>

namespace {

HMODULE g_module = nullptr;
SsnFsrDevice g_device{};
ffxFunctions g_functions{};
ffxContext g_context = nullptr;
SsnFsrContext g_sizes{};
SsnFsrFgStart g_fg{}; // frame generation's start (its device, when the upscaler is not AMD's)
void (*g_log)(const char* line) = nullptr; // the upscaler's or frame generation's, whichever started last
PFN_vkGetDeviceProcAddr g_get_device_proc = nullptr; // the same device for both
// The port's fsr_version (SsnFsrSetOptions): 0 the newest the kit offers for this card, 3 or 4 that
// generation. And whether the scene's colours are told to be non-linear (fsr_non_linear).
int g_wanted_version = 0;
int g_non_linear = 0;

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

// One of AMD's DLLs from this bridge's own folder.
HMODULE LoadBeside(const wchar_t* file) {
    HMODULE bridge = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           reinterpret_cast<LPCWSTR>(&g_module), &bridge)) {
        return nullptr;
    }
    wchar_t path[MAX_PATH]{};
    const DWORD length = GetModuleFileNameW(bridge, path, MAX_PATH);
    if (length == 0 || length >= MAX_PATH) {
        return nullptr;
    }
    wchar_t* name = wcsrchr(path, L'\\');
    if (name == nullptr || wcscpy_s(name + 1, MAX_PATH - (name + 1 - path), file) != 0) {
        return nullptr;
    }
    return LoadLibraryExW(path, nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
}

// Since SDK 2.0 the runtime is a small loader and one DLL per kind of effect, which the loader opens
// when a context of that kind is first asked for; it takes a DLL of that name already in the
// process. The bridge opens the effect's DLL itself first: it then comes from the bridge's folder,
// and a missing file is said by name. (The bridge of the 1.1.4 kit also pointed the DLL's Vulkan
// imports at logging stand-ins, to find which call the kit's swapchain refused; that is gone with
// SDK 2.x, whose licence allows the DLLs as they are, in binary form only.)
HMODULE g_upscaler_module = nullptr;
HMODULE g_fg_module = nullptr;

bool LoadEffect(HMODULE* module, const wchar_t* file) {
    if (*module == nullptr) {
        *module = LoadBeside(file);
        if (*module == nullptr) {
            char line[160];
            std::snprintf(line, sizeof(line), "loading %ls", file);
            Report(line, GetLastError());
            return false;
        }
    }
    return true;
}

// AMD's loader, beside this bridge, loaded once.
bool LoadRuntime() {
    if (g_module == nullptr) {
        g_module = LoadBeside(L"amd_fidelityfx_loader_vk.dll");
        if (g_module == nullptr) {
            Report("loading amd_fidelityfx_loader_vk.dll", GetLastError());
            return false;
        }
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
    const bool found = g_functions.CreateContext != nullptr && g_functions.DestroyContext != nullptr &&
                       g_functions.Dispatch != nullptr;
    if (!found) {
        Report("finding the functions of amd_fidelityfx_loader_vk.dll", 0);
    }
    return found;
}

int Start(const SsnFsrDevice* device) {
    g_device = *device;
    g_log = device->log;
    g_get_device_proc = device->get_device_proc;
    return LoadRuntime() && LoadEffect(&g_upscaler_module, L"amd_fidelityfx_upscaler_vk.dll") ? 1 : 0;
}

VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL GetDeviceProc(VkDevice device, const char* name) {
    // The v1.1.4 backend asks for the KHR spelling even on a Vulkan 1.3 device.
    // The core command is available without enabling the old extension name.
    if (std::strcmp(name, "vkGetBufferMemoryRequirements2KHR") == 0) {
        name = "vkGetBufferMemoryRequirements2";
    }
    return g_get_device_proc(device, name);
}

// The versions of one kind of context the kit offers for this card, as it lists them (the names are
// copied: the kit may overwrite its own on a later question).
struct KitVersion {
    uint64_t id;
    char name[48];
    int major; // the first number in the name: 4 for "4.1.2" or "FSR 4.1.2 *", 0 when there is none
};

size_t KitVersions(uint64_t create_type, const char* what, KitVersion* out, size_t capacity) {
    if (g_functions.Query == nullptr) {
        return 0;
    }
    VkDeviceContext device{g_device.device != VK_NULL_HANDLE ? g_device.device : g_fg.device,
                           g_device.physical != VK_NULL_HANDLE ? g_device.physical : g_fg.physical, &GetDeviceProc};
    uint64_t ids[16]{};
    const char* names[16]{};
    uint64_t count = std::size(ids);
    ffxQueryDescGetVersions query{};
    query.header.type = FFX_API_QUERY_DESC_TYPE_GET_VERSIONS;
    query.createDescType = create_type;
    query.device = &device;
    query.outputCount = &count;
    query.versionIds = ids;
    query.versionNames = names;
    const auto result = g_functions.Query(nullptr, &query.header);
    if (result != FFX_API_RETURN_OK) {
        Report("asking the kit for its versions", result);
        return 0;
    }
    size_t made = 0;
    for (uint64_t i = 0; i < count && i < std::size(ids) && made < capacity; ++i) {
        KitVersion& version = out[made++];
        version.id = ids[i];
        std::snprintf(version.name, sizeof(version.name), "%s", names[i] != nullptr ? names[i] : "?");
        version.major = 0;
        for (const char* at = version.name; *at != 0; ++at) {
            if (*at >= '0' && *at <= '9') {
                version.major = *at - '0';
                break;
            }
        }
        KitLine("AMD's kit offers %s version %s (id 0x%llx)", what, version.name,
                static_cast<unsigned long long>(version.id));
    }
    return made;
}

// The first (the kit lists the newest first) version of a generation, or null.
const KitVersion* VersionOf(const KitVersion* versions, size_t count, int major) {
    for (size_t i = 0; i < count; ++i) {
        if (versions[i].major == major) {
            return &versions[i];
        }
    }
    return nullptr;
}

// What a context turned out to be ("4.1.2", "3.1.6").
void ReportProvider(ffxContext* context, const char* what) {
    ffxQueryGetProviderVersion provider{};
    provider.header.type = FFX_API_QUERY_DESC_TYPE_GET_PROVIDER_VERSION;
    if (g_functions.Query != nullptr && g_functions.Query(context, &provider.header) == FFX_API_RETURN_OK &&
        provider.versionName != nullptr) {
        KitLine("%s in use: FSR %s", what, provider.versionName);
    }
}

int Prepare(const SsnFsrContext* context) {
    DestroyContext();
    g_sizes = *context;
    ffxCreateBackendVKDesc backend{};
    backend.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_BACKEND_VK;
    backend.deviceContext = {g_device.device, g_device.physical, &GetDeviceProc};

    // Required since SDK 2.1: the version of the interface this bridge was built against.
    ffxCreateContextDescUpscaleVersion built{};
    built.header = {FFX_API_CREATE_CONTEXT_DESC_TYPE_UPSCALE_VERSION, &backend.header};
    built.version = FFX_UPSCALER_VERSION;

    ffxCreateContextDescUpscale desc{};
    desc.header = {FFX_API_CREATE_CONTEXT_DESC_TYPE_UPSCALE, &built.header};
    desc.maxRenderSize = {context->render_width, context->render_height};
    desc.maxUpscaleSize = {context->output_width, context->output_height};
    desc.flags = FFX_UPSCALE_ENABLE_AUTO_EXPOSURE;
    if (context->depth_inverted) {
        desc.flags |= FFX_UPSCALE_ENABLE_DEPTH_INVERTED;
    }
    if (context->depth_infinite) {
        desc.flags |= FFX_UPSCALE_ENABLE_DEPTH_INFINITE;
    }
    if (g_non_linear) {
        desc.flags |= FFX_UPSCALE_ENABLE_NON_LINEAR_COLORSPACE;
    }

    // Which generation: none named leaves the choice to the kit (the newest this card can run, a
    // newer one from AMD's driver included); 3 or 4 names the newest of that generation. A named
    // generation the kit does not offer here, or a choice of the kit's that fails, falls back to
    // FSR 3, which runs on every card.
    KitVersion versions[16];
    const size_t count = KitVersions(FFX_API_CREATE_CONTEXT_DESC_TYPE_UPSCALE, "upscaler", versions, std::size(versions));
    const KitVersion* named = g_wanted_version != 0 ? VersionOf(versions, count, g_wanted_version) : nullptr;
    if (g_wanted_version != 0 && named == nullptr) {
        KitLine("FSR %d was asked for and the kit does not offer it for this card: the kit chooses", g_wanted_version);
    }
    ffxOverrideVersion pinned{};
    pinned.header.type = FFX_API_DESC_TYPE_OVERRIDE_VERSION;
    const auto create = [&](const KitVersion* version) {
        built.header.pNext = &backend.header;
        if (version != nullptr) {
            pinned.versionId = version->id;
            pinned.header.pNext = &backend.header;
            built.header.pNext = &pinned.header;
        }
        ffxContext created = nullptr;
        const auto result = g_functions.CreateContext(&created, &desc.header, nullptr);
        if (result != FFX_API_RETURN_OK) {
            char line[120];
            std::snprintf(line, sizeof(line), "creating the FSR upscaler (%s)", version != nullptr ? version->name : "the kit's choice");
            Report(line, result);
            return false;
        }
        g_context = created;
        return true;
    };
    if (!create(named)) {
        const KitVersion* three = VersionOf(versions, count, 3);
        if (three == nullptr || three == named || !create(three)) {
            return 0;
        }
    }
    ReportProvider(&g_context, "FSR upscaler");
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
    if (g_non_linear) {
        desc.flags |= FFX_UPSCALE_FLAG_NON_LINEAR_COLOR_SRGB;
    }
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
    backend.deviceContext = {g_fg.device, g_fg.physical, &GetDeviceProc};
    ffxCreateContextDescFrameGenerationVersion built{};
    built.header = {FFX_API_CREATE_CONTEXT_DESC_TYPE_FRAMEGENERATION_VERSION, &backend.header};
    built.version = FFX_FRAMEGENERATION_VERSION;
    ffxCreateContextDescFrameGeneration desc{};
    desc.header = {FFX_API_CREATE_CONTEXT_DESC_TYPE_FRAMEGENERATION, &built.header};
    desc.flags = FFX_FRAMEGENERATION_ENABLE_DEPTH_INVERTED; // the game's depth: the sky is 0
    desc.displaySize = {info.imageExtent.width, info.imageExtent.height};
    desc.maxRenderSize = {g_fg.max_render_width, g_fg.max_render_height};
    desc.backBufferFormat = ffxApiGetSurfaceFormatVK(info.imageFormat);
    // The generation, by the same rule as the upscaler's (Prepare).
    KitVersion versions[16];
    const size_t count = KitVersions(FFX_API_CREATE_CONTEXT_DESC_TYPE_FRAMEGENERATION, "frame generation", versions,
                                     std::size(versions));
    const KitVersion* named = g_wanted_version != 0 ? VersionOf(versions, count, g_wanted_version) : nullptr;
    ffxOverrideVersion pinned{};
    pinned.header.type = FFX_API_DESC_TYPE_OVERRIDE_VERSION;
    const auto create = [&](const KitVersion* version) {
        built.header.pNext = &backend.header;
        if (version != nullptr) {
            pinned.versionId = version->id;
            pinned.header.pNext = &backend.header;
            built.header.pNext = &pinned.header;
        }
        const auto result = g_functions.CreateContext(&g_fg_context, &desc.header, nullptr);
        if (result != FFX_API_RETURN_OK) {
            g_fg_context = nullptr;
            char line[120];
            std::snprintf(line, sizeof(line), "creating the frame generation context (%s)",
                          version != nullptr ? version->name : "the kit's choice");
            Report(line, result);
            return false;
        }
        return true;
    };
    if (!create(named)) {
        const KitVersion* three = VersionOf(versions, count, 3);
        if (three == nullptr || three == named || !create(three)) {
            return false;
        }
    }
    ReportProvider(&g_fg_context, "FSR frame generation");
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
    if (!LoadRuntime() || g_functions.Configure == nullptr || g_functions.Query == nullptr ||
        !LoadEffect(&g_fg_module, L"amd_fidelityfx_framegeneration_vk.dll")) {
        return 0;
    }
    const VkQueue* kit = start->kit_queues;
    if (g_swapchain_context != nullptr || kit[0] == kit[1] || kit[1] == kit[2] || kit[0] == kit[2]) {
        return 0;
    }
    ffxCreateContextDescFrameGenerationSwapChainVersionVK built{};
    built.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_FRAMEGENERATIONSWAPCHAIN_VERSION_VK;
    built.version = FFX_FRAMEGENERATION_SWAPCHAIN_VK_VERSION;
    ffxCreateContextDescFrameGenerationSwapChainVK desc{};
    desc.header = {FFX_API_CREATE_CONTEXT_DESC_TYPE_FGSWAPCHAIN_VK, &built.header};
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
    // The versions of the swapchain the runtime offers (the newest is taken: none is named).
    KitVersion swapchain_versions[16];
    KitVersions(FFX_API_CREATE_CONTEXT_DESC_TYPE_FGSWAPCHAIN_VK, "frame generation swapchain", swapchain_versions,
                std::size(swapchain_versions));
    auto result = g_functions.CreateContext(&g_swapchain_context, &desc.header, nullptr);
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

extern "C" __declspec(dllexport) void SsnFsrSetOptions(int version, int non_linear) {
    g_wanted_version = version == 3 || version == 4 ? version : 0;
    g_non_linear = non_linear != 0;
}

extern "C" __declspec(dllexport) const SsnFsrApi* SsnFsrGetApi(uint32_t version) {
    return version == SSN_FSR_INTERFACE_VERSION ? &kApi : nullptr;
}

extern "C" __declspec(dllexport) const SsnFsrFgApi* SsnFsrGetFrameGenerationApi(uint32_t version) {
    if (version == SSN_FSR_FG_CAMERA_INTERFACE_VERSION) {
        return &kCameraFgApi;
    }
    return version == SSN_FSR_FG_INTERFACE_VERSION ? &kFgApi : nullptr;
}
