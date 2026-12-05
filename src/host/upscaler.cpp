// SPDX-License-Identifier: GPL-3.0-or-later
#include "host/upscaler.h"

#include <atomic>
#include <cmath>
#include <string>

#include "base/log.h"
#include "core/addrspace.h"
#include "core/runtime.h"
#include "host/dlss.h"
#include "host/dlssg.h"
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

// ssn_fsr.dll, beside the program, loaded once (the upscaler and frame generation share it).
HMODULE LoadBridge() {
    static HMODULE module = nullptr;
    static bool tried = false;
    if (tried) {
        return module;
    }
    tried = true;
    wchar_t program[MAX_PATH]{};
    const DWORD length = GetModuleFileNameW(nullptr, program, MAX_PATH);
    if (length == 0 || length >= MAX_PATH) {
        return nullptr;
    }
    std::wstring bridge(program, length);
    bridge.resize(bridge.find_last_of(L"\\/") + 1);
    bridge += L"ssn_fsr.dll";
    module = LoadLibraryExW(bridge.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
    if (module == nullptr) {
        LOG_WARN(kLog, "ssn_fsr.dll could not be loaded (Windows error %lu)", GetLastError());
        return module;
    }
    // Which FSR the kit is to run (fsr_version), before anything of the bridge starts.
    const auto options = reinterpret_cast<PFN_SsnFsrSetOptions>(
        reinterpret_cast<void*>(GetProcAddress(module, SSN_FSR_OPTIONS_EXPORT_NAME)));
    const auto& config = Config::Get();
    if (options != nullptr) {
        options(static_cast<int>(config.fsr_version), config.fsr_non_linear ? 1 : 0);
    } else if (config.fsr_version != 0 || config.fsr_non_linear) {
        LOG_WARN(kLog, "ssn_fsr.dll is an older bridge: fsr_version and fsr_non_linear have no effect");
    }
    return module;
}

const SsnFsrApi* Load() {
    const HMODULE module = LoadBridge();
    if (module == nullptr) {
        return nullptr;
    }
    const auto get = reinterpret_cast<PFN_SsnFsrGetApi>(
        reinterpret_cast<void*>(GetProcAddress(module, SSN_FSR_EXPORT_NAME)));
    const SsnFsrApi* api = get == nullptr ? nullptr : get(SSN_FSR_INTERFACE_VERSION);
    if (api == nullptr || api->version != SSN_FSR_INTERFACE_VERSION || !api->start || !api->prepare ||
        !api->evaluate || !api->stop) {
        LOG_WARN(kLog, "ssn_fsr.dll does not provide interface %u", SSN_FSR_INTERFACE_VERSION);
        return nullptr; // the module stays: frame generation may still be in it
    }
    return api;
}

const SsnFsrFgApi* g_fg_api = nullptr;
std::atomic<bool> g_fg_on{false}; // read by the presenter's thread too (presents)
std::atomic<bool> g_camera_image_supported{false}; // set by the linker before guest entry

template <typename T>
bool ReadGuest(u64 address, T& value) {
    return address >= AddrSpace::kImageBase &&
           address <= AddrSpace::kArenaBase + AddrSpace::kArenaSize - sizeof(value) &&
           ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<const void*>(address), &value,
                             sizeof(value), nullptr);
}

float Dot(const float* a, const float* b) {
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

std::optional<SsnFsrFgCameraInfo> CameraPoseFromProjection(const float (&rendered)[5][4],
                                                          const float (&projection)[4][4]) {
    // At camera +0x420 the game stores the final eye, then the camera-relative view-projection.
    // In the perspective projection at +0x1c0, clip W comes from forward, while clip X and Y
    // contain the right and up scale plus any off-centre projection shift.
    const float x = projection[0][0];
    const float y = projection[1][1];
    const float w = projection[2][3];
    if (!(std::abs(x) > 1e-6f && std::abs(y) > 1e-6f && std::abs(w) > 1e-6f) ||
        projection[0][1] != 0.0f || projection[0][3] != 0.0f ||
        projection[1][0] != 0.0f || projection[1][3] != 0.0f) {
        return std::nullopt;
    }
    SsnFsrFgCameraInfo pose{};
    for (u32 row = 0; row < 3; ++row) {
        if (!std::isfinite(rendered[0][row])) {
            return std::nullopt;
        }
        pose.position[row] = rendered[0][row];
        pose.forward[row] = rendered[row + 1][3] / w;
        pose.right[row] = (rendered[row + 1][0] - projection[2][0] * pose.forward[row]) / x;
        pose.up[row] = (rendered[row + 1][1] - projection[2][1] * pose.forward[row]) / y;
    }
    for (float* axis : {pose.right, pose.up, pose.forward}) {
        const float length_squared = Dot(axis, axis);
        if (!(std::abs(length_squared - 1.0f) < 0.02f)) {
            return std::nullopt;
        }
        const float length = std::sqrt(length_squared);
        for (u32 i = 0; i < 3; ++i) {
            axis[i] /= length;
        }
    }
    if (std::abs(Dot(pose.right, pose.up)) >= 0.02f || std::abs(Dot(pose.right, pose.forward)) >= 0.02f ||
        std::abs(Dot(pose.up, pose.forward)) >= 0.02f) {
        return std::nullopt;
    }
    return pose;
}

} // namespace

void SetCameraImageSupported(bool supported) {
    g_camera_image_supported = supported;
    const auto& config = Config::Get();
    if (!supported && (config.upscaler_camera_cuts || config.fsr_fg_camera_info)) {
        LOG_WARN("upscaler.camera", "camera options require the supported 1.07 executable");
    }
}

bool CameraImageSupported() {
    return g_camera_image_supported;
}

CameraSample ReadCameraSample(bool cuts) {
    constexpr u64 kRenderCamera = 0x807f2d2b8;
    constexpr u64 kActiveSequence = 0x807d3b738;
    constexpr u64 kPauseCount = 0x801d1f7fc;
    constexpr u64 kForegroundMovie = 0x801d1fb0a;
    CameraSample sample{};
    if (ReadGuest(kRenderCamera, sample.camera) && sample.camera >= AddrSpace::kImageBase &&
        sample.camera <= AddrSpace::kArenaBase + AddrSpace::kArenaSize - 0x698) {
        float rendered[5][4]{};
        float projection[4][4]{};
        if (ReadGuest(sample.camera + 0x420, rendered) && ReadGuest(sample.camera + 0x1c0, projection)) {
            sample.pose = CameraPoseFromProjection(rendered, projection);
        }
        // The game's motion pass skips its normal history setup while this mode is nonzero.
        s32 history = 0;
        if (cuts && ReadGuest(sample.camera + 0x694, history)) {
            sample.history = history;
        }
    }
    if (!cuts) {
        return sample;
    }
    u64 sequence = 0;
    if (ReadGuest(kActiveSequence, sequence)) {
        // State 3 plays the sequence. Its chunk and shot indices update after the readiness gate.
        s32 state = 0;
        s32 fields[3]{}; // accepted chunk, local time (unused), accepted shot
        if (sequence == 0) {
            sample.shot = CameraShot{};
        } else if (sequence >= AddrSpace::kImageBase &&
                   sequence <= AddrSpace::kArenaBase + AddrSpace::kArenaSize - 0x114 &&
                   ReadGuest(sequence + 0x34, state)) {
            if (state != 3) {
                sample.shot = CameraShot{};
            } else if (ReadGuest(sequence + 0x108, fields) && fields[0] >= 0 && fields[2] >= 0) {
                sample.shot = CameraShot{sequence, fields[0], fields[2]};
            }
        }
    }
    s32 pause_count = 0;
    u8 movie = 0;
    if (ReadGuest(kPauseCount, pause_count) && ReadGuest(kForegroundMovie, movie)) {
        sample.blocked = pause_count > 0 || movie != 0;
    }
    return sample;
}

const char* CameraCutReason(const CameraSample& previous, const CameraSample& current) {
    if (current.history.value_or(0) != 0 &&
        (previous.camera != current.camera || previous.history != current.history)) {
        return "native camera history";
    }
    if (previous.shot && current.shot && previous.shot != current.shot) {
        return "Polycut shot";
    }
    if (previous.blocked == true && current.blocked == false) {
        return "return from pause menu or movie";
    }
    if (previous.pose && current.pose) {
        constexpr float kJump = 2000.0f; // 20 m between adjacent submitted frames
        float delta[3]{};
        for (u32 i = 0; i < 3; ++i) {
            delta[i] = current.pose->position[i] - previous.pose->position[i];
        }
        if (Dot(delta, delta) >= kJump * kJump) {
            return "camera position jump";
        }
    }
    return nullptr;
}

const SsnFsrFgApi* FrameGenerationApi() {
    static bool tried = false;
    if (tried) {
        return g_fg_api;
    }
    tried = true;
    if (Host::Dlssg::Wanted()) { // frame_generation=dlss: NVIDIA's kit fills the same table
        g_fg_api = Host::Dlssg::Api();
        return g_fg_api;
    }
    const HMODULE module = LoadBridge();
    if (module == nullptr) {
        return nullptr;
    }
    const auto get = reinterpret_cast<PFN_SsnFsrGetFrameGenerationApi>(
        reinterpret_cast<void*>(GetProcAddress(module, SSN_FSR_FG_EXPORT_NAME)));
    const bool camera_info = Config::Get().fsr_fg_camera_info;
    const SsnFsrFgApi* api = nullptr;
    if (get != nullptr) {
        api = camera_info ? get(SSN_FSR_FG_CAMERA_INTERFACE_VERSION) : nullptr;
        if (api == nullptr) {
            api = get(SSN_FSR_FG_INTERFACE_VERSION);
        }
    }
    if (api == nullptr ||
        (api->version != SSN_FSR_FG_INTERFACE_VERSION && api->version != SSN_FSR_FG_CAMERA_INTERFACE_VERSION) ||
        !api->start || !api->wait || !api->resize || !api->prepare || !api->frame || !api->presents) {
        LOG_WARN("fsr.fg", "ssn_fsr.dll has no frame generation (interface %u): an older bridge",
                 SSN_FSR_FG_INTERFACE_VERSION);
        return nullptr;
    }
    if (camera_info && (api->version != SSN_FSR_FG_CAMERA_INTERFACE_VERSION || !api->prepare_with_camera)) {
        LOG_WARN("fsr.fg", "camera info requires frame generation interface %u", SSN_FSR_FG_CAMERA_INTERFACE_VERSION);
    }
    g_fg_api = api;
    return api;
}

void SetFrameGenerationOn(bool on) {
    g_fg_on = on && g_fg_api != nullptr;
}

bool FrameGenerationCameraInfoAvailable() {
    return g_fg_on && g_fg_api->version == SSN_FSR_FG_CAMERA_INTERFACE_VERSION && g_fg_api->prepare_with_camera;
}

bool PrepareFrameGeneration(const SsnFsrFgPrepare& prepare, const SsnFsrFgCameraInfo* camera) {
    if (!g_fg_on) {
        return false;
    }
    if (camera != nullptr && FrameGenerationCameraInfoAvailable()) {
        return g_fg_api->prepare_with_camera(&prepare, camera) != 0;
    }
    return g_fg_api->prepare(&prepare) != 0;
}

bool FrameGenerationFrame(const SsnFsrFgFrame& frame) {
    return g_fg_on && g_fg_api->frame(&frame) != 0;
}

u64 FrameGenerationPresents() {
    return g_fg_on ? g_fg_api->presents() : 0;
}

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
        LOG_WARN(kLog, "FSR needs ssn_fsr.dll, amd_fidelityfx_loader_vk.dll and amd_fidelityfx_upscaler_vk.dll next to "
                       "the program");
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
