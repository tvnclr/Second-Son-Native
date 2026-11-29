// SPDX-License-Identifier: MIT
#include "ssn_fsr.h"

#include <cstdio>
#include <cstring>
#include <cwchar>
#include <windows.h>

#include <ffx_api/ffx_api_loader.h>
#include <ffx_api/ffx_upscale.h>
#include <ffx_api/vk/ffx_api_vk.h>

namespace {

HMODULE g_module = nullptr;
SsnFsrDevice g_device{};
ffxFunctions g_functions{};
ffxContext g_context = nullptr;
SsnFsrContext g_sizes{};

void Report(const char* operation, unsigned long result) {
    if (g_device.log != nullptr) {
        char line[160];
        std::snprintf(line, sizeof(line), "%s failed (code %lu)", operation, result);
        g_device.log(line);
    }
}

void DestroyContext() {
    if (g_context != nullptr) {
        g_functions.DestroyContext(&g_context, nullptr);
        g_context = nullptr;
    }
}

int Start(const SsnFsrDevice* device) {
    g_device = *device;
    if (g_module == nullptr) {
        HMODULE bridge = nullptr;
        if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                                   GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                               reinterpret_cast<LPCWSTR>(&g_module), &bridge)) {
            return 0;
        }
        wchar_t path[MAX_PATH]{};
        const DWORD length = GetModuleFileNameW(bridge, path, MAX_PATH);
        if (length == 0 || length >= MAX_PATH) {
            return 0;
        }
        wchar_t* name = wcsrchr(path, L'\\');
        if (name == nullptr || wcscpy_s(name + 1, MAX_PATH - (name + 1 - path), L"amd_fidelityfx_vk.dll") != 0) {
            return 0;
        }
        g_module = LoadLibraryExW(path, nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
        if (g_module == nullptr) {
            Report("loading amd_fidelityfx_vk.dll", GetLastError());
            return 0;
        }
        ffxLoadFunctions(&g_functions, g_module);
    }
    return g_functions.CreateContext != nullptr && g_functions.DestroyContext != nullptr &&
           g_functions.Dispatch != nullptr;
}

VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL GetDeviceProc(VkDevice device, const char* name) {
    // The v1.1.4 backend asks for the KHR spelling even on a Vulkan 1.3 device.
    // The core command is available without enabling the old extension name.
    if (std::strcmp(name, "vkGetBufferMemoryRequirements2KHR") == 0) {
        name = "vkGetBufferMemoryRequirements2";
    }
    return g_device.get_device_proc(device, name);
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

} // namespace

extern "C" __declspec(dllexport) const SsnFsrApi* SsnFsrGetApi(uint32_t version) {
    return version == SSN_FSR_INTERFACE_VERSION ? &kApi : nullptr;
}
