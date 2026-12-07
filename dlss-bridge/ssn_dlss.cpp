// SPDX-License-Identifier: MIT
// ssn_dlss.dll: the port's optional DLSS bridge (the interface is in ssn_dlss.h). It speaks to
// NVIDIA's NGX library on the port's Vulkan device. Built only when NVIDIA's DLSS SDK is in
// third_party\DLSS (tools/fetch-deps.ps1 -Dlss).
#include "ssn_dlss.h"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <string>

#include "nvsdk_ngx_helpers.h"
#include "nvsdk_ngx_helpers_vk.h"

namespace {

// NGX asks every program for an identifier. Without one handed out by NVIDIA, a program made
// on its own engine gives a GUID of its own with the engine type "custom".
constexpr const char* kProjectId = "3ca80570-a0e5-4e70-968f-e5ada9e3b2ff";
constexpr const char* kEngineVersion = "1.0";

struct Bridge {
    std::wstring dll_dir;
    std::wstring data_dir;
    const wchar_t* paths[1] = {};
    NVSDK_NGX_FeatureCommonInfo common{};
    SsnDlssLog log = nullptr;
    bool verbose = false;
    bool started = false;
    VkDevice device = VK_NULL_HANDLE;
    NVSDK_NGX_Parameter* capabilities = nullptr;
    // The DLSS feature in use and what it was made for; the ones replaced wait for stop (the card
    // may still be running commands that use them).
    NVSDK_NGX_Handle* feature = nullptr;
    uint32_t in_width = 0, in_height = 0, out_width = 0, out_height = 0;
    int mode = 0;
    int flags = 0;
    int preset = 0;
    NVSDK_NGX_Handle* replaced[8] = {};
    uint32_t replaced_count = 0;
    uint32_t failures = 0;
};

Bridge g;

void Say(const char* format, ...) {
    if (g.log == nullptr) {
        return;
    }
    char line[768];
    va_list args;
    va_start(args, format);
    std::vsnprintf(line, sizeof(line), format, args);
    va_end(args);
    g.log(line);
}

// NGX's own lines, one at a time (they end with a line break, which the port's log adds itself).
void NVSDK_CONV OnNgxLine(const char* message, NVSDK_NGX_Logging_Level, NVSDK_NGX_Feature) {
    if (g.log == nullptr || message == nullptr) {
        return;
    }
    char line[768];
    std::snprintf(line, sizeof(line), "ngx: %s", message);
    size_t length = std::strlen(line);
    while (length > 0 && (line[length - 1] == '\n' || line[length - 1] == '\r')) {
        line[--length] = '\0';
    }
    g.log(line);
}

NVSDK_NGX_FeatureDiscoveryInfo Discovery() {
    NVSDK_NGX_FeatureDiscoveryInfo info{};
    info.SDKVersion = NVSDK_NGX_Version_API;
    info.FeatureID = NVSDK_NGX_Feature_SuperSampling;
    info.Identifier.IdentifierType = NVSDK_NGX_Application_Identifier_Type_Project_Id;
    info.Identifier.v.ProjectDesc.ProjectId = kProjectId;
    info.Identifier.v.ProjectDesc.EngineType = NVSDK_NGX_ENGINE_TYPE_CUSTOM;
    info.Identifier.v.ProjectDesc.EngineVersion = kEngineVersion;
    info.ApplicationDataPath = g.data_dir.c_str();
    info.FeatureInfo = &g.common;
    return info;
}

int Copy(uint32_t count, const VkExtensionProperties* properties, SsnDlssExtensions* out) {
    out->count = 0;
    if (count > SSN_DLSS_MAX_EXTENSIONS) {
        Say("DLSS asks for %u Vulkan extensions, more than the %u the port takes", count,
            SSN_DLSS_MAX_EXTENSIONS);
        return 0;
    }
    for (uint32_t i = 0; i < count; ++i) {
        std::snprintf(out->names[i], sizeof(out->names[i]), "%s", properties[i].extensionName);
    }
    out->count = count;
    return 1;
}

int Setup(const SsnDlssSetup* setup) {
    g.log = setup->log;
    g.verbose = setup->verbose != 0;
    g.dll_dir = setup->dll_dir != nullptr ? setup->dll_dir : L"";
    g.data_dir = setup->data_dir != nullptr ? setup->data_dir : L".";
    g.paths[0] = g.dll_dir.c_str();
    g.common = {};
    if (!g.dll_dir.empty()) {
        g.common.PathListInfo.Path = g.paths;
        g.common.PathListInfo.Length = 1;
    }
    // NGX writes its own log files into data_dir (about 190 lines at each start); only with
    // `verbose` do its lines also go to the port's log, and in full detail.
    g.common.LoggingInfo.LoggingCallback = g.verbose ? &OnNgxLine : nullptr;
    g.common.LoggingInfo.MinimumLoggingLevel = g.verbose ? NVSDK_NGX_LOGGING_LEVEL_VERBOSE
                                                         : NVSDK_NGX_LOGGING_LEVEL_ON;
    g.common.LoggingInfo.DisableOtherLoggingSinks = false;
    return 1;
}

int InstanceExtensions(SsnDlssExtensions* out) {
    const NVSDK_NGX_FeatureDiscoveryInfo info = Discovery();
    uint32_t count = 0;
    VkExtensionProperties* properties = nullptr;
    const NVSDK_NGX_Result result =
        NVSDK_NGX_VULKAN_GetFeatureInstanceExtensionRequirements(&info, &count, &properties);
    if (NVSDK_NGX_FAILED(result)) {
        Say("the instance extensions DLSS needs could not be read (NGX result 0x%08x)", result);
        return 0;
    }
    return Copy(count, properties, out);
}

int DeviceExtensions(VkInstance instance, VkPhysicalDevice physical, SsnDlssExtensions* out) {
    const NVSDK_NGX_FeatureDiscoveryInfo info = Discovery();
    NVSDK_NGX_FeatureRequirement need{};
    NVSDK_NGX_Result result = NVSDK_NGX_VULKAN_GetFeatureRequirements(instance, physical, &info, &need);
    if (NVSDK_NGX_FAILED(result)) {
        Say("whether this card can run DLSS could not be read (NGX result 0x%08x)", result);
        return 0;
    }
    if (need.FeatureSupported != NVSDK_NGX_FeatureSupportResult_Supported) {
        Say("this PC cannot run DLSS (reasons 0x%x: 2 the driver is too old, 4 the graphics card, "
            "8 Windows is too old (needs %s), 16 not made for this system)",
            static_cast<unsigned>(need.FeatureSupported), need.MinOSVersion);
        return 0;
    }
    uint32_t count = 0;
    VkExtensionProperties* properties = nullptr;
    result = NVSDK_NGX_VULKAN_GetFeatureDeviceExtensionRequirements(instance, physical, &info, &count,
                                                                     &properties);
    if (NVSDK_NGX_FAILED(result)) {
        Say("the device extensions DLSS needs could not be read (NGX result 0x%08x)", result);
        return 0;
    }
    return Copy(count, properties, out);
}

void Stop() {
    for (uint32_t i = 0; i < g.replaced_count; ++i) {
        NVSDK_NGX_VULKAN_ReleaseFeature(g.replaced[i]);
    }
    g.replaced_count = 0;
    if (g.feature != nullptr) {
        NVSDK_NGX_VULKAN_ReleaseFeature(g.feature);
        g.feature = nullptr;
    }
    if (g.capabilities != nullptr) {
        NVSDK_NGX_VULKAN_DestroyParameters(g.capabilities);
        g.capabilities = nullptr;
    }
    if (g.started) {
        NVSDK_NGX_VULKAN_Shutdown1(g.device);
        g.started = false;
    }
}

int Start(const SsnDlssDevice* device) {
    NVSDK_NGX_Result result = NVSDK_NGX_VULKAN_Init_with_ProjectID(
        kProjectId, NVSDK_NGX_ENGINE_TYPE_CUSTOM, kEngineVersion, g.data_dir.c_str(), device->instance,
        device->physical, device->device, device->get_instance_proc, device->get_device_proc, &g.common,
        NVSDK_NGX_Version_API);
    if (NVSDK_NGX_FAILED(result)) {
        Say("NGX did not start on the port's device (NGX result 0x%08x)", result);
        return 0;
    }
    g.device = device->device;
    g.started = true;
    result = NVSDK_NGX_VULKAN_GetCapabilityParameters(&g.capabilities);
    if (NVSDK_NGX_FAILED(result)) {
        Say("NGX gave no capability list (NGX result 0x%08x)", result);
        Stop();
        return 0;
    }
    int available = 0;
    int needs_driver = 0;
    int init_result = 0;
    unsigned int driver_major = 0;
    unsigned int driver_minor = 0;
    NVSDK_NGX_Parameter_GetI(g.capabilities, NVSDK_NGX_Parameter_SuperSampling_Available, &available);
    NVSDK_NGX_Parameter_GetI(g.capabilities, NVSDK_NGX_Parameter_SuperSampling_NeedsUpdatedDriver, &needs_driver);
    NVSDK_NGX_Parameter_GetUI(g.capabilities, NVSDK_NGX_Parameter_SuperSampling_MinDriverVersionMajor, &driver_major);
    NVSDK_NGX_Parameter_GetUI(g.capabilities, NVSDK_NGX_Parameter_SuperSampling_MinDriverVersionMinor, &driver_minor);
    NVSDK_NGX_Parameter_GetI(g.capabilities, NVSDK_NGX_Parameter_SuperSampling_FeatureInitResult, &init_result);
    if (needs_driver != 0) {
        Say("DLSS needs a newer graphics driver (at least %u.%u)", driver_major, driver_minor);
    }
    if (available == 0) {
        Say("DLSS is not available (NGX result 0x%08x; is nvngx_dlss.dll in dlss_dir or next to "
            "the program?)", static_cast<unsigned>(init_result));
        Stop();
        return 0;
    }
    return 1;
}

int RenderSize(uint32_t out_width, uint32_t out_height, int mode, SsnDlssSizes* out) {
    if (g.capabilities == nullptr) {
        return 0;
    }
    NVSDK_NGX_PerfQuality_Value quality;
    switch (mode) {
    case SSN_DLSS_DLAA: quality = NVSDK_NGX_PerfQuality_Value_DLAA; break;
    case SSN_DLSS_QUALITY: quality = NVSDK_NGX_PerfQuality_Value_MaxQuality; break;
    case SSN_DLSS_BALANCED: quality = NVSDK_NGX_PerfQuality_Value_Balanced; break;
    case SSN_DLSS_PERFORMANCE: quality = NVSDK_NGX_PerfQuality_Value_MaxPerf; break;
    case SSN_DLSS_ULTRA_PERFORMANCE: quality = NVSDK_NGX_PerfQuality_Value_UltraPerformance; break;
    default: return 0;
    }
    *out = {};
    float sharpness = 0.0f; // no longer used by DLSS; the call still fills it
    const NVSDK_NGX_Result result = NGX_DLSS_GET_OPTIMAL_SETTINGS(
        g.capabilities, out_width, out_height, quality, &out->width, &out->height, &out->max_width,
        &out->max_height, &out->min_width, &out->min_height, &sharpness);
    if (NVSDK_NGX_FAILED(result) || out->width == 0 || out->height == 0) {
        Say("DLSS gave no render size for %ux%u in mode %d (NGX result 0x%08x)", out_width, out_height,
            mode, result);
        return 0;
    }
    return 1;
}

NVSDK_NGX_PerfQuality_Value QualityOf(int mode) {
    switch (mode) {
    case SSN_DLSS_DLAA: return NVSDK_NGX_PerfQuality_Value_DLAA;
    case SSN_DLSS_BALANCED: return NVSDK_NGX_PerfQuality_Value_Balanced;
    case SSN_DLSS_PERFORMANCE: return NVSDK_NGX_PerfQuality_Value_MaxPerf;
    case SSN_DLSS_ULTRA_PERFORMANCE: return NVSDK_NGX_PerfQuality_Value_UltraPerformance;
    default: return NVSDK_NGX_PerfQuality_Value_MaxQuality;
    }
}

NVSDK_NGX_Resource_VK ResourceOf(const SsnDlssImage& image, bool written) {
    const VkImageSubresourceRange range{image.aspect, 0, 1, 0, 1};
    return NVSDK_NGX_Create_ImageView_Resource_VK(image.view, image.image, range, image.format, image.width,
                                                  image.height, written);
}

int Evaluate(const SsnDlssFrame* frame) {
    if (g.capabilities == nullptr) {
        return 0;
    }
    const int flags = NVSDK_NGX_DLSS_Feature_Flags_MVLowRes |
                      (frame->depth_inverted != 0 ? NVSDK_NGX_DLSS_Feature_Flags_DepthInverted : 0) |
                      (frame->motion_jittered != 0 ? NVSDK_NGX_DLSS_Feature_Flags_MVJittered : 0);
    bool reset = frame->reset != 0;
    if (g.feature == nullptr || g.in_width != frame->render_width || g.in_height != frame->render_height ||
        g.out_width != frame->output.width || g.out_height != frame->output.height || g.mode != frame->mode ||
        g.flags != flags || g.preset != frame->preset) {
        if (g.feature != nullptr) {
            // At most one is replaced a frame: the oldest kept was replaced at least 8 frames ago, so
            // the card has finished with it (the port keeps far fewer frames on their way).
            if (g.replaced_count == sizeof(g.replaced) / sizeof(g.replaced[0])) {
                NVSDK_NGX_VULKAN_ReleaseFeature(g.replaced[0]);
                for (uint32_t i = 1; i < g.replaced_count; ++i) {
                    g.replaced[i - 1] = g.replaced[i];
                }
                --g.replaced_count;
            }
            g.replaced[g.replaced_count++] = g.feature;
            g.feature = nullptr;
        }
        // The model for every quality mode (the kit takes the one of the mode it is made for); 0 leaves
        // the kit's own choice (K for DLAA, Quality and Balanced, M for Performance, L for Ultra
        // performance in kit 310).
        static const char* const kPresetFor[] = {
            NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_DLAA, NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_Quality,
            NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_Balanced, NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_Performance,
            NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_UltraPerformance,
            NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_UltraQuality};
        for (const char* name : kPresetFor) {
            NVSDK_NGX_Parameter_SetUI(g.capabilities, name, static_cast<unsigned int>(frame->preset));
        }
        NVSDK_NGX_DLSS_Create_Params create{};
        create.Feature.InWidth = frame->render_width;
        create.Feature.InHeight = frame->render_height;
        create.Feature.InTargetWidth = frame->output.width;
        create.Feature.InTargetHeight = frame->output.height;
        create.Feature.InPerfQualityValue = QualityOf(frame->mode);
        create.InFeatureCreateFlags = flags;
        create.InEnableOutputSubrects = false;
        const NVSDK_NGX_Result result =
            NGX_VULKAN_CREATE_DLSS_EXT(frame->commands, 1, 1, &g.feature, g.capabilities, &create);
        if (NVSDK_NGX_FAILED(result) || g.feature == nullptr) {
            Say("DLSS could not be made for %ux%u -> %ux%u (NGX result 0x%08x)", frame->render_width,
                frame->render_height, frame->output.width, frame->output.height, result);
            g.feature = nullptr;
            return 0;
        }
        g.in_width = frame->render_width;
        g.in_height = frame->render_height;
        g.out_width = frame->output.width;
        g.out_height = frame->output.height;
        g.mode = frame->mode;
        g.flags = flags;
        g.preset = frame->preset;
        reset = true;
        Say("DLSS made: the scene at %ux%u completed to %ux%u (mode %d, flags 0x%x, model %s%c; the kit's own log "
            "names the one it took)",
            g.in_width, g.in_height, g.out_width, g.out_height, g.mode, static_cast<unsigned>(flags),
            g.preset == 0 ? "the kit's default" : "preset ", g.preset == 0 ? ' ' : static_cast<char>('A' + g.preset - 1));
    }
    NVSDK_NGX_Resource_VK colour = ResourceOf(frame->colour, false);
    NVSDK_NGX_Resource_VK depth = ResourceOf(frame->depth, false);
    NVSDK_NGX_Resource_VK motion = ResourceOf(frame->motion, false);
    NVSDK_NGX_Resource_VK output = ResourceOf(frame->output, true);
    NVSDK_NGX_VK_DLSS_Eval_Params eval{};
    eval.Feature.pInColor = &colour;
    eval.Feature.pInOutput = &output;
    eval.pInDepth = &depth;
    eval.pInMotionVectors = &motion;
    eval.InJitterOffsetX = frame->jitter_x;
    eval.InJitterOffsetY = frame->jitter_y;
    eval.InRenderSubrectDimensions.Width = frame->render_width;
    eval.InRenderSubrectDimensions.Height = frame->render_height;
    eval.InReset = reset ? 1 : 0;
    eval.InMVScaleX = frame->motion_scale_x;
    eval.InMVScaleY = frame->motion_scale_y;
    NVSDK_NGX_Resource_VK bias;
    if (frame->bias_mask.image != VK_NULL_HANDLE) {
        bias = ResourceOf(frame->bias_mask, false);
        eval.pInBiasCurrentColorMask = &bias;
    }
    const NVSDK_NGX_Result result = NGX_VULKAN_EVALUATE_DLSS_EXT(frame->commands, g.feature, g.capabilities, &eval);
    if (NVSDK_NGX_FAILED(result)) {
        if (g.failures++ < 5) {
            Say("DLSS did not run this frame (NGX result 0x%08x)", result);
        }
        return 0;
    }
    return 1;
}

} // namespace

extern "C" __declspec(dllexport) const SsnDlssApi* SsnDlssGetApi(uint32_t version) {
    static const SsnDlssApi api = {SSN_DLSS_INTERFACE_VERSION, &Setup, &InstanceExtensions, &DeviceExtensions,
                                   &Start, &RenderSize, &Evaluate, &Stop};
    return version == SSN_DLSS_INTERFACE_VERSION ? &api : nullptr;
}
