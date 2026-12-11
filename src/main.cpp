// SPDX-License-Identifier: GPL-3.0-or-later
// ssn.exe: loads inFAMOUS Second Son's own program files and runs them inside this process.
// The start-up sequence is the one of docs/m1-contract.md, section 1.
#include <set>
#include <map>
#include <array>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>

#include <windows.h>
#include <shellapi.h>

#include "gpu/pipeline_list.h"
#include "gpu/renderer.h"
#include "gpu/shader_packs.h"
#include "base/log.h"
#include "core/addrspace.h"
#include "core/guest_thread.h"
#include "core/modules.h"
#include "core/replay.h"
#include "core/runtime.h"
#include "core/tls.h"
#include "hle/hle.h"
#include "host/mouse_camera.h"
#include "host/presenter.h"
#include "host/progress_window.h"
#include "host/upscaler.h"
#include "libs/gnm_gpu.h"

namespace {

constexpr u64 kMinMainStack = 8_MB;
constexpr u64 kMaxMainStack = 256_MB;
// Process parameter block of a PS4 executable (SCE_PROCPARAM): at +0x30 a pointer to the 32-bit
// stack size the game wants for its main thread.
constexpr u64 kProcParamMainStackSize = 0x30;

Log::Level ParseLevel(const std::string& text) {
    if (text == "trace") {
        return Log::Level::Trace;
    }
    if (text == "debug") {
        return Log::Level::Debug;
    }
    if (text == "warn") {
        return Log::Level::Warn;
    }
    if (text == "error") {
        return Log::Level::Error;
    }
    return Log::Level::Info;
}

void MakeFolder(const std::wstring& path) {
    if (!path.empty()) {
        std::error_code ignored;
        std::filesystem::create_directories(path, ignored);
    }
}

u64 MainThreadStackSize() {
    u64 size = kMinMainStack;
    const Modules::Module* main_module = Modules::Main();
    if (main_module == nullptr || main_module->proc_param == 0 ||
        main_module->proc_param_size < kProcParamMainStackSize + 8) {
        return size;
    }
    u64 pointer = 0;
    std::memcpy(&pointer,
                reinterpret_cast<const void*>(main_module->proc_param + kProcParamMainStackSize),
                sizeof(pointer));
    if (pointer >= main_module->base && pointer + 4 <= main_module->base + main_module->size) {
        u32 asked = 0;
        std::memcpy(&asked, reinterpret_cast<const void*>(pointer), sizeof(asked));
        LOG_INFO("main", "the game asks for a main thread stack of 0x%x bytes", asked);
        if (asked > size && asked <= kMaxMainStack) {
            size = asked;
        }
    }
    return size;
}

// --replay: the settings of the recorded run come first (what the game read at its start shaped the
// recorded command buffers: the render size, DLSS), then this run's own, which win. Keys that only
// concern the recorded run itself are left out.
bool LoadWithRecording(int argc, wchar_t** argv, std::string* error) {
    const std::filesystem::path name = Config::Get().replay;
    const std::filesystem::path folder =
        name.is_absolute() ? name : std::filesystem::path(Config::Get().root_dir) / L"local" / L"captures" / L"replay" / name;
    FILE* file = _wfopen((folder / L"header.txt").c_str(), L"rb");
    if (file == nullptr) {
        *error = "no recording at " + folder.string();
        return false;
    }
    std::string text(1u << 16, ' ');
    text.resize(std::fread(text.data(), 1, text.size(), file));
    std::fclose(file);
    const size_t at = text.find("\ncommand: ");
    const size_t end = at == std::string::npos ? at : text.find('\n', at + 1);
    if (at == std::string::npos || end == std::string::npos) {
        *error = "the recording's header has no command line";
        return false;
    }
    const std::string line = text.substr(at + 10, end - at - 10);
    std::wstring wide(static_cast<size_t>(MultiByteToWideChar(CP_UTF8, 0, line.data(), static_cast<int>(line.size()),
                                                              nullptr, 0)),
                      L' ');
    MultiByteToWideChar(CP_UTF8, 0, line.data(), static_cast<int>(line.size()), wide.data(), static_cast<int>(wide.size()));
    int count = 0;
    LPWSTR* recorded = CommandLineToArgvW(wide.c_str(), &count);
    static const std::set<std::wstring> kLeftOut = {L"replay_record", L"replay_at", L"replay_frames", L"replay_live_picture",
                                                    L"timeout_seconds", L"gpu_save", L"gpu_frame_at", L"display",
                                                    L"moment_at", L"moment_report", L"log_file", L"pad_walk",
                                                    // a recording of the player's own session (an F8 mark)
                                                    L"moment_again", L"moment_replay", L"moment_replay_test_free_gb", L"input_record", L"input_replay",
                                                    L"fullscreen", L"hero_put", L"hero_put_at", L"hero_face", L"sound"};
    static std::vector<std::wstring> kept;
    kept.clear();
    kept.push_back(argv[0]);
    for (int i = 1; recorded != nullptr && i < count; ++i) {
        const std::wstring arg = recorded[i];
        const size_t equals = arg.find(L'=');
        if (arg.rfind(L"--", 0) != 0 || equals == std::wstring::npos) {
            continue;
        }
        if (kLeftOut.count(arg.substr(2, equals - 2)) == 0) {
            kept.push_back(arg);
        }
    }
    LocalFree(recorded);
    for (int i = 1; i < argc; ++i) {
        kept.push_back(argv[i]);
    }
    static std::vector<wchar_t*> pointers;
    pointers.clear();
    for (std::wstring& arg : kept) {
        pointers.push_back(arg.data());
    }
    return Config::Load(static_cast<int>(pointers.size()), pointers.data(), error);
}

DWORD WINAPI ReplayMain(void*) {
    Replay::Play();
}

PS4_ABI void* GameMain(void*) {
    Linker::RunGame();
    Runtime::Shutdown(0, "the game's entry point returned");
}

} // namespace

int wmain(int argc, wchar_t** argv) {
    std::string error;
    if (!Config::Load(argc, argv, &error) || (!Config::Get().replay.empty() && !LoadWithRecording(argc, argv, &error))) {
        std::fprintf(stderr, "ssn: %s\n", error.c_str());
        return 1;
    }
    const Config::Settings& config = Config::Get();
    MakeFolder(std::filesystem::path(config.log_file).parent_path().wstring());
    MakeFolder(config.user_dir);
    if (!config.log_file.empty()) { // the last runs' logs are kept: ssn.1.log is the one before this
        const std::filesystem::path log = config.log_file;
        std::error_code ignored;
        for (int n = 4; n >= 1; --n) {
            std::filesystem::path older = log, newer = log;
            older.replace_extension(L"." + std::to_wstring(n + 1) + L".log");
            newer.replace_extension(L"." + std::to_wstring(n) + L".log");
            std::filesystem::rename(newer, older, ignored);
        }
        std::filesystem::path previous = log;
        previous.replace_extension(L".1.log");
        std::filesystem::rename(log, previous, ignored);
    }
    Log::Init(config.log_file.empty() ? nullptr : config.log_file.c_str(),
              ParseLevel(config.log_level));
    { // the arguments of this run, so a log says which settings it had (the judge, 11/12/2026)
        std::string line;
        for (int i = 1; i < argc; ++i) {
            const std::wstring arg = argv[i];
            line += (i > 1 ? " " : "") + std::string(arg.begin(), arg.end());
        }
        LOG_INFO("runtime", "arguments: %s", line.c_str());
    }
    // Windows 11 slows a process down to save power (lower processor speed, coarse timers) when its
    // window is not in front and it plays no sound. A game is not background work: opt out.
    if (config.full_speed) {
        PROCESS_POWER_THROTTLING_STATE state{};
        state.Version = PROCESS_POWER_THROTTLING_CURRENT_VERSION;
        state.ControlMask = PROCESS_POWER_THROTTLING_EXECUTION_SPEED | PROCESS_POWER_THROTTLING_IGNORE_TIMER_RESOLUTION;
        state.StateMask = 0;
        const BOOL done = SetProcessInformation(GetCurrentProcess(), ProcessPowerThrottling, &state, sizeof(state));
        const DWORD error = done ? 0 : GetLastError();
        LOG_INFO("runtime", "full_speed: power throttling of the process turned off: %s (error %lu)",
                 done ? "yes" : "no", error);
        if (!done) { // an older Windows that does not know the timer part: the speed part alone (fifth review, R6)
            state.ControlMask = PROCESS_POWER_THROTTLING_EXECUTION_SPEED;
            const BOOL speed = SetProcessInformation(GetCurrentProcess(), ProcessPowerThrottling, &state, sizeof(state));
            LOG_INFO("runtime", "full_speed: the processor speed part alone: %s (error %lu)", speed ? "yes" : "no",
                     speed ? 0ul : GetLastError());
        }
    }

    if (!config.pipeline_list_out.empty()) { // a tool: the player's list of pipelines into the shipped one
        const int code = Gpu::PipelineList::Merge(config.pipeline_list_out);
        Log::Flush();
        return code;
    }
    if (config.scan_packs) { // a look at the game's shader packs, nothing else
        SetPriorityClass(GetCurrentProcess(), BELOW_NORMAL_PRIORITY_CLASS); // hours of reading: stay out of the way
        std::map<std::array<u32, 3>, u64> shapes;
        std::set<std::pair<u32, u32>> programs;
        const Gpu::ShaderPacks::Totals totals = Gpu::ShaderPacks::Scan(
            config.game_base_dir, config.game_patch_dir, [&](const Gpu::ShaderPacks::ComputeProgram& program) {
                ++shapes[{program.threads[0], program.threads[1], program.threads[2]}];
                programs.insert({program.hash, program.bytes});
            });
        std::printf("shader packs: %u read (%llu MiB) in %.1f s; %u hold compute programs, %u of them left alone "
                    "(headers and code do not pair up); %llu compute programs handed over, %zu different ones\n",
                    totals.files, totals.bytes >> 20, totals.milliseconds / 1000.0, totals.with_programs,
                    totals.refused, totals.programs, programs.size());
        for (const auto& [shape, count] : shapes) {
            std::printf("  groups of %ux%ux%u: %llu\n", shape[0], shape[1], shape[2], count);
        }
        for (const std::wstring& name : totals.refused_names) {
            std::printf("  left alone: %ls\n", name.c_str());
        }
        Gpu::Renderer::KeepPackPrograms(); // and into the cache, as the first start does
        if (config.scan_translate) {
            Gpu::Renderer::CheckPackPrograms();
        }
        Log::Flush();
        return 0;
    }
    if (!AddrSpace::Init(&error)) {
        LOG_ERROR("main", "address space: %s", error.c_str());
        Log::Flush();
        return 1;
    }
    if (!Tls::Init(&error) || !Thunks::Init(&error)) {
        LOG_ERROR("main", "start-up: %s", error.c_str());
        Log::Flush();
        return 1;
    }
    if (!config.names_file.empty() && !Hle::LoadNames(config.names_file.c_str())) {
        LOG_WARN("main", "no name dictionary: unknown functions will show as NIDs");
    }
    Hle::Finalize();
    LOG_INFO("main", "%u PS4 functions and objects are provided by this program", Hle::Count());
    Crash::Install();

    if (!config.replay.empty()) { // a recording played back: no game, the same window and card
        if (config.window && !Host::Presenter::Start(&error)) {
            LOG_ERROR("main", "no window: %s (the replay continues without one)", error.c_str());
        }
        Config::ChooseUpscalerSize(Host::Upscaler::InitialFsrMode());
        Runtime::StartWatchdog(config.timeout_seconds);
        // The walker runs on the game's thread with its big stack: here a thread with one as big.
        HANDLE thread = CreateThread(nullptr, 64_MB, &ReplayMain, nullptr, STACK_SIZE_PARAM_IS_A_RESERVATION, nullptr);
        if (thread == nullptr) {
            Runtime::Shutdown(3, "replay: its thread could not be made (Windows error %lu)", GetLastError());
        }
        WaitForSingleObject(thread, INFINITE);
        return 0;
    }

    // FSR and DLSS can ask for different scene sizes. With FSR installed, choose on the
    // Vulkan device before the linker patches the render size into the game's executable.
    const bool early_presenter = config.window && !config.load_only && config.fsr_files;
    if (early_presenter && !Host::Presenter::Start(&error)) {
        LOG_ERROR("main", "no window: %s (the run continues without one)", error.c_str());
    }
    Config::ChooseUpscalerSize(Host::Upscaler::InitialFsrMode());
    if (!Linker::LoadGame(&error)) {
        Runtime::Shutdown(1, "the game could not be loaded: %s", error.c_str());
    }
    if (config.load_only) {
        Runtime::Shutdown(0, "load only, as asked");
    }
    if (config.window) {
        Host::MouseCamera::Install(); // before the game's entry: the camera's store gets the mouse's routine
    }

    if (config.window && !early_presenter && !Host::Presenter::Start(&error)) {
        LOG_ERROR("main", "no window: %s (the run continues without one)", error.c_str());
    }

    Runtime::StartWatchdog(config.timeout_seconds);
    // A start that sometimes took 34 s, with nothing in the log: where the game waits.
    // The first-start preparation screen (host/progress_window.h) counts as progress: the game sends
    // no picture while it shows, and that is not a stop (it logged every thread's place 10 s into
    // a first start). While it shows, the value changes every second; the count logged on a real
    // stop is the plain number of pictures.
    Runtime::WatchProgress([] {
        static bool tick = false;
        const u64 flips = Gpu::GetCounters().flips;
        if (Host::ProgressWindow::Shown()) {
            tick = !tick;
            return flips | (tick ? 1ull << 62 : 1ull << 61);
        }
        return flips;
    }, 10, "picture to the screen");

    // The game's main thread: a thread of its own, because the stack Windows gave this one is
    // small and PS4 code does not grow its stack page by page.
    GuestThread::Params params;
    params.entry = &GameMain;
    params.stack_size = MainThreadStackSize();
    params.name = "main";
    GuestThread::Thread* thread = GuestThread::Create(params, &error);
    if (thread == nullptr) {
        Runtime::Shutdown(1, "the game's main thread could not be created: %s", error.c_str());
    }
    GuestThread::Join(thread, nullptr);
    Runtime::Shutdown(0, "the game's main thread ended");
}
