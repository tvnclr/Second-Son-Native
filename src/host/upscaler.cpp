// SPDX-License-Identifier: GPL-3.0-or-later
#include "host/upscaler.h"

#include <string>

#include "base/log.h"
#include "core/runtime.h"
#include "host/dlss.h"
#include "host/notice.h"

namespace Host::Upscaler {
namespace {

constexpr const char* kLog = "fsr";
const SsnFsrApi* g_api = nullptr;
SsnFsrDevice g_device{};
SsnFsrContext g_context{};
bool g_ready = false;
bool g_prepared = false;

void OnLine(const char* line) {
    LOG_INFO(kLog, "%s", line);
}

const SsnFsrApi* Load() {
    wchar_t program[MAX_PATH]{};
    const DWORD length = GetModuleFileNameW(nullptr, program, MAX_PATH);
    if (length == 0 || length >= MAX_PATH) {
        return nullptr;
    }
    std::wstring bridge(program, length);
    bridge.resize(bridge.find_last_of(L"\\/") + 1);
    bridge += L"ssn_fsr.dll";
    const HMODULE module = LoadLibraryExW(bridge.c_str(), nullptr,
                                          LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
    if (module == nullptr) {
        LOG_WARN(kLog, "ssn_fsr.dll could not be loaded (Windows error %lu)", GetLastError());
        return nullptr;
    }
    const auto get = reinterpret_cast<PFN_SsnFsrGetApi>(
        reinterpret_cast<void*>(GetProcAddress(module, SSN_FSR_EXPORT_NAME)));
    const SsnFsrApi* api = get == nullptr ? nullptr : get(SSN_FSR_INTERFACE_VERSION);
    if (api == nullptr || api->version != SSN_FSR_INTERFACE_VERSION || !api->start || !api->prepare ||
        !api->evaluate || !api->stop) {
        LOG_WARN(kLog, "ssn_fsr.dll does not provide interface %u", SSN_FSR_INTERFACE_VERSION);
        FreeLibrary(module);
        return nullptr;
    }
    return api;
}

} // namespace

u32 FsrMode() {
    const auto& config = Config::Get();
    return config.fsr != 0 ? config.fsr : config.dlss;
}

void StartFsr(VkPhysicalDevice physical, VkDevice device, bool separate_depth_stencil) {
    const auto& config = Config::Get();
    if (FsrMode() == 0 || (!config.fsr_files && config.fsr == 0)) {
        return;
    }
    if (!config.fsr_files) {
        LOG_WARN(kLog, "FSR needs ssn_fsr.dll and amd_fidelityfx_vk.dll next to the program");
        return;
    }
    if (!separate_depth_stencil) {
        LOG_WARN(kLog, "FSR needs separateDepthStencilLayouts to read the game's depth image");
        return;
    }
    g_api = Load();
    g_device = {physical, device, Vk::vkGetDeviceProcAddr, &OnLine};
    g_ready = g_api != nullptr && g_api->start(&g_device);
    if (!g_ready) {
        return;
    }
    // A runtime DLL loading successfully does not establish that the device can run it.
    // Preflight the initial FSR context before the linker chooses the game's scene size.
    if (!Host::Dlss::Ready()) {
        const bool native = FsrMode() == SSN_FSR_NATIVE;
        constexpr u32 kHeight = 1080;
        constexpr u32 kWidth = 1920;
        const u32 whole = config.render_height & ~7u;
        const u32 height = config.render_scene_height == 0 ? Config::FsrSceneHeight(FsrMode())
                                                           : config.render_scene_height & ~7u;
        if ((whole != 0 && whole != kHeight) || height < 360 || height > kHeight ||
            native != (height == kHeight)) {
            LOG_WARN(kLog, "FSR mode %u cannot run with the requested scene and output heights", FsrMode());
            g_ready = false;
            return;
        }
        g_ready = PrepareFsr({(height * 16 / 9 + 7) & ~7u, height, kWidth, kHeight,
                             static_cast<int>(FsrMode()), 1, 0});
    }
    if (g_ready) {
        LOG_INFO(kLog, "the FSR Vulkan bridge is ready (mode %u)", FsrMode());
    }
}

Kind Initial() {
    return !Host::Dlss::Ready() && g_ready ? Kind::Fsr : Kind::Dlss;
}

u32 InitialFsrMode() {
    return Initial() == Kind::Fsr ? FsrMode() : 0;
}

bool Ready(Kind kind) {
    return kind == Kind::Fsr ? g_ready : Host::Dlss::Ready();
}

bool NativeFsr() {
    const auto& config = Config::Get();
    return FsrMode() == SSN_FSR_NATIVE &&
           ((config.render_scene_height & ~7u) == 0 || (config.render_scene_height & ~7u) == 1080) &&
           ((config.render_height & ~7u) == 0 || (config.render_height & ~7u) == 1080);
}

bool FitsFsrScene(u32 width, u32 height) {
    return (width == 1920 && height == 1080) ? NativeFsr() : (width < 1920 && height < 1080);
}

bool FsrFallback() {
    return Config::Get().dlss != 0 && Ready(Kind::Fsr);
}

void AnnounceFsrFallback() {
    static bool announced = false;
    if (!announced) {
        announced = true;
        LOG_INFO(kLog, "DLSS is unavailable: using FSR (mode %u)", FsrMode());
        Host::Notice::Show(L"DLSS is unavailable. Using FSR.", 5000);
    }
}

bool FsrPrepared(const SsnFsrContext& context) {
    return g_prepared && context.render_width == g_context.render_width &&
           context.render_height == g_context.render_height && context.output_width == g_context.output_width &&
           context.output_height == g_context.output_height && context.mode == g_context.mode &&
           context.depth_inverted == g_context.depth_inverted && context.depth_infinite == g_context.depth_infinite;
}

bool PrepareFsr(const SsnFsrContext& context) {
    g_prepared = g_ready && g_api->prepare(&context);
    g_context = context;
    return g_prepared;
}

bool EvaluateFsr(const SsnFsrFrame& frame) {
    return g_prepared && g_api->evaluate(&frame);
}

bool ResetFsr() {
    if (g_api == nullptr) {
        return false;
    }
    g_api->stop();
    g_prepared = false;
    g_ready = g_api->start(&g_device) != 0;
    return g_ready && PrepareFsr(g_context);
}

} // namespace Host::Upscaler
