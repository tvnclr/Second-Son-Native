// SPDX-License-Identifier: GPL-3.0-or-later
// ssn.exe: loads inFAMOUS Second Son's own program files and runs them inside this process.
// The start-up sequence is the one of docs/m1-contract.md, section 1.
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>

#include <windows.h>

#include "base/log.h"
#include "core/addrspace.h"
#include "core/guest_thread.h"
#include "core/modules.h"
#include "core/runtime.h"
#include "core/tls.h"
#include "hle/hle.h"
#include "host/presenter.h"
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

PS4_ABI void* GameMain(void*) {
    Linker::RunGame();
    Runtime::Shutdown(0, "the game's entry point returned");
}

} // namespace

int wmain(int argc, wchar_t** argv) {
    std::string error;
    if (!Config::Load(argc, argv, &error)) {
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

    if (!Linker::LoadGame(&error)) {
        Runtime::Shutdown(1, "the game could not be loaded: %s", error.c_str());
    }
    if (config.load_only) {
        Runtime::Shutdown(0, "load only, as asked");
    }

    if (config.window && !Host::Presenter::Start(&error)) {
        LOG_ERROR("main", "no window: %s (the run continues without one)", error.c_str());
    }

    Runtime::StartWatchdog(config.timeout_seconds);
    // A start that sometimes took 34 s, with nothing in the log: where the game waits.
    Runtime::WatchProgress([] { return Gpu::GetCounters().flips; }, 10, "picture to the screen");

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
