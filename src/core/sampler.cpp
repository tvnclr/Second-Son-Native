// SPDX-License-Identifier: GPL-3.0-or-later
// cpu_samples: where the walker's thread spends its time, function by function.
//
// A helper thread stops the walker's thread for a moment (SuspendThread) many times a second,
// reads its registers and follows its call stack with the unwind tables (.pdata) every module of
// the process carries. The tables are looked up here, in a list made while the thread runs: the
// system's own lookup takes locks the stopped thread may be holding, and for the same reason
// nothing is allocated while it is stopped. The stack is only read inside the thread's own stack
// range, and a frame outside every module (the game's code) ends the walk. Stopping a thread
// writes nothing on its stack (the game's code keeps data below its stack pointer).
//
// At the end of the run the addresses get names from the debugging symbols (dbghelp, loaded only
// then) and the log lists where the thread was (own time) and what was on its stack (time inside,
// callees included), as milliseconds a frame. local\captures\cpu-samples.txt keeps the stacks
// themselves, the most frequent first, for the callers of a function.
#include "core/sampler.h"

#include <windows.h>
#include <dbghelp.h>
#include <psapi.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <map>
#include <string>
#include <unordered_map>
#include <vector>

#include "base/log.h"
#include "core/runtime.h"

namespace Sampler {
namespace {

constexpr const char* kLog = "sampler";
constexpr u32 kMostFrames = 64;    // frames followed per look
constexpr u64 kListEveryMs = 2000; // the list of modules is made again this often
constexpr size_t kOwnLines = 40, kInsideLines = 60, kStacksKept = 3000;

struct Module {
    u64 base = 0;
    u64 end = 0;
    const RUNTIME_FUNCTION* functions = nullptr; // sorted by start, as the linker writes them
    u32 count = 0;
};

struct Shared {
    HANDLE thread = nullptr; // the walker's thread
    u64 stack_low = 0, stack_high = 0;
    HANDLE helper = nullptr; // INVALID_HANDLE_VALUE: could not be started
    std::atomic<bool> stop{false};
    std::atomic<u64> frames{0};
    // Written by the helper only; read by the report once the helper has ended.
    std::map<std::vector<u64>, u32> stacks;
    u64 looks = 0, missed = 0;
    u64 first_ms = 0, last_ms = 0, first_frame = 0, last_frame = 0;
};

Shared g;

std::string Narrow(const wchar_t* text) {
    char buffer[2048];
    const int n = WideCharToMultiByte(CP_UTF8, 0, text, -1, buffer, sizeof(buffer), nullptr, nullptr);
    return n > 0 ? std::string(buffer) : std::string("?");
}

// Every module of the process with its unwind table. Each is pinned (never unloaded), so its
// table stays readable while a stopped thread is walked.
std::vector<Module> ListModules() {
    std::vector<Module> list;
    HMODULE handles[1024];
    DWORD bytes = 0;
    if (!K32EnumProcessModules(GetCurrentProcess(), handles, sizeof(handles), &bytes)) {
        return list;
    }
    const u32 count = std::min<u32>(bytes / sizeof(HMODULE), 1024);
    for (u32 i = 0; i < count; ++i) {
        HMODULE pinned = nullptr;
        if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                                reinterpret_cast<LPCWSTR>(handles[i]), &pinned)) {
            continue;
        }
        const u64 base = reinterpret_cast<u64>(pinned);
        const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
        if (dos->e_magic != IMAGE_DOS_SIGNATURE) {
            continue;
        }
        const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
        if (nt->Signature != IMAGE_NT_SIGNATURE || nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC) {
            continue;
        }
        Module m;
        m.base = base;
        m.end = base + nt->OptionalHeader.SizeOfImage;
        const IMAGE_DATA_DIRECTORY& table = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXCEPTION];
        if (table.VirtualAddress != 0 && table.Size >= sizeof(RUNTIME_FUNCTION)) {
            m.functions = reinterpret_cast<const RUNTIME_FUNCTION*>(base + table.VirtualAddress);
            m.count = table.Size / sizeof(RUNTIME_FUNCTION);
        }
        list.push_back(m);
    }
    std::sort(list.begin(), list.end(), [](const Module& a, const Module& b) { return a.base < b.base; });
    return list;
}

const Module* ModuleAt(const std::vector<Module>& modules, u64 address) {
    const auto after = std::upper_bound(modules.begin(), modules.end(), address,
                                        [](u64 a, const Module& m) { return a < m.base; });
    if (after == modules.begin()) {
        return nullptr;
    }
    const Module& m = *(after - 1);
    return address < m.end ? &m : nullptr;
}

// The unwind entry of the function holding `address`, or null (a leaf function: none).
const RUNTIME_FUNCTION* FunctionAt(const Module& m, u64 address) {
    const u32 offset = static_cast<u32>(address - m.base);
    u32 low = 0, high = m.count;
    while (low < high) {
        const u32 middle = (low + high) / 2;
        if (m.functions[middle].BeginAddress <= offset) {
            low = middle + 1;
        } else {
            high = middle;
        }
    }
    if (low == 0 || offset >= m.functions[low - 1].EndAddress) {
        return nullptr;
    }
    const RUNTIME_FUNCTION* f = &m.functions[low - 1];
    if ((f->UnwindData & 1) != 0) { // an entry that points to the function's main entry
        f = reinterpret_cast<const RUNTIME_FUNCTION*>(m.base + (f->UnwindData & ~1u));
    }
    return f;
}

bool InStack(u64 address) {
    return address >= g.stack_low && address + 8 <= g.stack_high;
}

// Follows the stopped thread's stack from `c`; returns how many frames were written.
u32 Walk(const std::vector<Module>& modules, CONTEXT& c, u64* frames) {
    u32 n = 0;
    frames[n++] = c.Rip;
    while (n < kMostFrames) {
        const Module* m = ModuleAt(modules, c.Rip);
        if (m == nullptr) {
            // The game's code: no unwind tables, but it keeps the chain of frame pointers (every
            // function starts with push rbp; mov rbp, rsp): [rbp] the caller's rbp, [rbp + 8] the
            // return address. Followed while it stays inside the stack and goes up.
            u64 frame = c.Rbp;
            while (n < kMostFrames && InStack(frame) && InStack(frame + 8)) {
                const u64 back = *reinterpret_cast<const u64*>(frame + 8);
                const u64 next = *reinterpret_cast<const u64*>(frame);
                if (back == 0 || ModuleAt(modules, back) != nullptr) {
                    break; // the end, or the port's code that called into the game
                }
                frames[n++] = back;
                if (next <= frame) {
                    break;
                }
                frame = next;
            }
            break;
        }
        if (!InStack(c.Rsp)) {
            break; // a stack this walk cannot trust
        }
        const RUNTIME_FUNCTION* f = m->count != 0 ? FunctionAt(*m, c.Rip) : nullptr;
        const u64 before = c.Rsp;
        if (f == nullptr) { // a leaf function: its return address is on top of the stack
            c.Rip = *reinterpret_cast<const u64*>(c.Rsp);
            c.Rsp += 8;
        } else {
            // UNWIND_INFO: byte 1 the prologue's size, byte 3 the frame register (low four bits).
            // Past the prologue the unwind reads memory through that register: it must point
            // into the stack too.
            const u8* info = reinterpret_cast<const u8*>(m->base + f->UnwindData);
            const u32 frame_register = info[3] & 0xF;
            const DWORD64 registers[16] = {c.Rax, c.Rcx, c.Rdx, c.Rbx, c.Rsp, c.Rbp, c.Rsi, c.Rdi,
                                           c.R8,  c.R9,  c.R10, c.R11, c.R12, c.R13, c.R14, c.R15};
            const bool past_prologue = c.Rip - (m->base + f->BeginAddress) >= info[1];
            if (frame_register != 0 && past_prologue && !InStack(registers[frame_register])) {
                break;
            }
            void* handler_data = nullptr;
            DWORD64 establisher = 0;
            RtlVirtualUnwind(UNW_FLAG_NHANDLER, m->base, c.Rip, const_cast<RUNTIME_FUNCTION*>(f), &c,
                             &handler_data, &establisher, nullptr);
        }
        if (c.Rip == 0 || c.Rsp <= before || c.Rsp > g.stack_high) {
            break;
        }
        frames[n++] = c.Rip;
    }
    return n;
}

DWORD WINAPI HelperMain(void*) {
    const Config::Settings& config = Config::Get();
    const u64 from_ms = static_cast<u64>(config.cpu_samples_at) * 1000;
    while (Log::Milliseconds() < from_ms && !g.stop.load()) {
        Sleep(50);
    }
    const u32 rate = std::min<u32>(std::max<u32>(config.cpu_samples, 1), 10000);
    // CREATE_WAITABLE_TIMER_HIGH_RESOLUTION (Windows 10 1803 and later), as in kernel/sync.cpp.
    const HANDLE timer = CreateWaitableTimerExW(nullptr, nullptr, 0x00000002, TIMER_ALL_ACCESS);
    std::vector<Module> modules = ListModules();
    u64 listed_ms = Log::Milliseconds();
    g.first_ms = listed_ms;
    g.first_frame = g.frames.load();
    LOG_INFO(kLog, "looking at the walker's thread %u times a second from here on (%zu modules)", rate,
             modules.size());
    u64 frames[kMostFrames];
    std::vector<u64> key;
    key.reserve(kMostFrames);
    while (!g.stop.load(std::memory_order_relaxed)) {
        LARGE_INTEGER due;
        due.QuadPart = -static_cast<LONGLONG>(10'000'000 / rate); // relative, 100 ns units
        if (timer != nullptr && SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE)) {
            WaitForSingleObject(timer, INFINITE);
        } else {
            Sleep(1);
        }
        const u64 now = Log::Milliseconds();
        if (now - listed_ms >= kListEveryMs) {
            modules = ListModules();
            listed_ms = now;
        }
        if (SuspendThread(g.thread) == static_cast<DWORD>(-1)) {
            ++g.missed;
            continue;
        }
        // From here to ResumeThread: no allocation, no lock (the thread may hold the heap's).
        CONTEXT c{};
        c.ContextFlags = CONTEXT_CONTROL | CONTEXT_INTEGER;
        const u32 n = GetThreadContext(g.thread, &c) ? Walk(modules, c, frames) : 0;
        ResumeThread(g.thread);
        if (n == 0) {
            ++g.missed;
            continue;
        }
        key.assign(frames, frames + n);
        ++g.stacks[key];
        ++g.looks;
    }
    g.last_ms = Log::Milliseconds();
    g.last_frame = g.frames.load();
    if (timer != nullptr) {
        CloseHandle(timer);
    }
    return 0;
}

// Names of addresses, from the debugging symbols: "module!function". Code outside every module
// is the game's (or made at run time).
class Names {
public:
    bool Start() {
        const HMODULE dbghelp = LoadLibraryW(L"dbghelp.dll");
        if (dbghelp == nullptr) {
            return false;
        }
        using SetOptions = DWORD(WINAPI*)(DWORD);
        using Initialize = BOOL(WINAPI*)(HANDLE, PCWSTR, BOOL);
        const auto set_options = reinterpret_cast<SetOptions>(GetProcAddress(dbghelp, "SymSetOptions"));
        const auto initialize = reinterpret_cast<Initialize>(GetProcAddress(dbghelp, "SymInitializeW"));
        from_address_ = reinterpret_cast<FromAddress>(GetProcAddress(dbghelp, "SymFromAddrW"));
        if (set_options == nullptr || initialize == nullptr || from_address_ == nullptr) {
            from_address_ = nullptr;
            return false;
        }
        set_options(SYMOPT_UNDNAME | SYMOPT_DEFERRED_LOADS | SYMOPT_FAIL_CRITICAL_ERRORS);
        if (!initialize(GetCurrentProcess(), nullptr, TRUE)) {
            from_address_ = nullptr;
            return false;
        }
        return true;
    }

    // The number of the function holding `address` (one number per name).
    u32 Of(u64 address) {
        if (const auto found = ids_.find(address); found != ids_.end()) {
            return found->second;
        }
        const auto [entry, fresh] = numbers_.try_emplace(Name(address), static_cast<u32>(names_.size()));
        if (fresh) {
            names_.push_back(entry->first);
        }
        ids_.emplace(address, entry->second);
        return entry->second;
    }

    const std::string& operator[](u32 id) const { return names_[id]; }
    size_t size() const { return names_.size(); }

private:
    using FromAddress = BOOL(WINAPI*)(HANDLE, DWORD64, PDWORD64, PSYMBOL_INFOW);

    std::string Name(u64 address) const {
        HMODULE module = nullptr;
        if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                reinterpret_cast<LPCWSTR>(address), &module)) {
            return "(outside every module: the game's code)";
        }
        wchar_t file[MAX_PATH] = {};
        K32GetModuleBaseNameW(GetCurrentProcess(), module, file, MAX_PATH);
        std::string text = Narrow(file);
        alignas(SYMBOL_INFOW) unsigned char buffer[sizeof(SYMBOL_INFOW) + 1024 * sizeof(wchar_t)] = {};
        auto* symbol = reinterpret_cast<SYMBOL_INFOW*>(buffer);
        symbol->SizeOfStruct = sizeof(SYMBOL_INFOW);
        symbol->MaxNameLen = 1024;
        DWORD64 displacement = 0;
        if (from_address_ != nullptr && from_address_(GetCurrentProcess(), address, &displacement, symbol)) {
            text += "!" + Narrow(symbol->Name);
        } else {
            text += "!(no name)";
        }
        return text;
    }

    FromAddress from_address_ = nullptr;
    std::unordered_map<u64, u32> ids_;
    std::unordered_map<std::string, u32> numbers_;
    std::vector<std::string> names_;
};

void Report() {
    if (g.helper == nullptr || g.helper == INVALID_HANDLE_VALUE) {
        return;
    }
    g.stop.store(true);
    if (WaitForSingleObject(g.helper, 5000) != WAIT_OBJECT_0) {
        LOG_WARN(kLog, "the helper thread did not stop: no report");
        return;
    }
    if (g.looks == 0) {
        LOG_INFO(kLog, "no looks at the walker's thread were taken (%llu missed)", g.missed);
        return;
    }
    Names names;
    if (!names.Start()) {
        LOG_WARN(kLog, "dbghelp could not be started: functions are named by their module only");
    }
    std::unordered_map<u32, u64> own, inside;
    std::vector<u32> seen;
    for (const auto& [stack, count] : g.stacks) {
        seen.clear();
        for (size_t i = 0; i < stack.size(); ++i) {
            // A return address points past its call, which may be the last instruction of the
            // calling function: one byte back is inside the call.
            const u32 id = names.Of(i == 0 ? stack[i] : stack[i] - 1);
            if (i == 0) {
                own[id] += count;
            }
            if (std::find(seen.begin(), seen.end(), id) == seen.end()) {
                seen.push_back(id);
                inside[id] += count;
            }
        }
    }
    const u64 ms = g.last_ms > g.first_ms ? g.last_ms - g.first_ms : 1;
    const u64 frames = g.last_frame - g.first_frame;
    const double frame_ms = frames != 0 ? static_cast<double>(ms) / static_cast<double>(frames) : 0.0;
    LOG_INFO(kLog, "%llu looks at the walker's thread in %.1f s (%llu could not be taken); %llu frames of %.2f ms "
                   "on average in that time",
             g.looks, static_cast<double>(ms) / 1000.0, g.missed, frames, frame_ms);
    const auto list = [&](const std::unordered_map<u32, u64>& counts, size_t lines, const char* title) {
        std::vector<std::pair<u64, u32>> sorted;
        for (const auto& [id, count] : counts) {
            sorted.emplace_back(count, id);
        }
        std::sort(sorted.begin(), sorted.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
        LOG_INFO(kLog, "%s (ms a frame, share of the looks):", title);
        for (size_t i = 0; i < sorted.size() && i < lines; ++i) {
            const double share = static_cast<double>(sorted[i].first) / static_cast<double>(g.looks);
            LOG_INFO(kLog, "  %7.3f ms %5.1f%%  %.220s", share * frame_ms, share * 100.0,
                     names[sorted[i].second].c_str());
        }
    };
    list(own, kOwnLines, "where the walker's thread was, its own time");
    list(inside, kInsideLines, "what was on its stack, time inside with what it called");

    // The game's code has no names here: its busiest places, as addresses (16-byte steps) to look
    // up in a listing of the game's program (the image is mapped where its listing starts).
    const auto in_game = [](u64 address) {
        HMODULE module = nullptr;
        return !GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                   reinterpret_cast<LPCWSTR>(address), &module);
    };
    std::unordered_map<u64, u64> places;
    std::unordered_map<u64, std::map<std::string, u64>> callers; // per place: its game callers, 3 deep
    for (const auto& [stack, count] : g.stacks) {
        if (!in_game(stack[0])) {
            continue;
        }
        const u64 place = stack[0] & ~0xFull;
        places[place] += count;
        std::string chain;
        for (size_t f = 1; f < stack.size() && f < 4; ++f) {
            char part[32];
            std::snprintf(part, sizeof(part), "%s%#llx", f == 1 ? "" : " <- ", stack[f]);
            chain += part;
        }
        callers[place][chain.empty() ? std::string("?") : chain] += count;
    }
    std::vector<std::pair<u64, u64>> busiest;
    for (const auto& [address, count] : places) {
        busiest.emplace_back(count, address);
    }
    std::sort(busiest.begin(), busiest.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
    LOG_INFO(kLog, "the busiest places in the game's code (ms a frame, share of the looks), with the return "
                   "addresses of their callers:");
    for (size_t i = 0; i < busiest.size() && i < 12; ++i) {
        const double share = static_cast<double>(busiest[i].first) / static_cast<double>(g.looks);
        LOG_INFO(kLog, "  %7.3f ms %5.1f%%  %#llx", share * frame_ms, share * 100.0, busiest[i].second);
        std::vector<std::pair<u64, std::string>> chains;
        for (const auto& [chain, count] : callers[busiest[i].second]) {
            chains.emplace_back(count, chain);
        }
        std::sort(chains.begin(), chains.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
        for (size_t k = 0; k < chains.size() && k < 3; ++k) {
            LOG_INFO(kLog, "               %5.1f%% of those from %s",
                     100.0 * static_cast<double>(chains[k].first) / static_cast<double>(busiest[i].first),
                     chains[k].second.c_str());
        }
    }

    // The stacks themselves, most frequent first: who calls what.
    std::vector<std::pair<u32, const std::vector<u64>*>> stacks;
    for (const auto& [stack, count] : g.stacks) {
        stacks.emplace_back(count, &stack);
    }
    std::sort(stacks.begin(), stacks.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
    const std::wstring path = Config::Get().root_dir + L"\\local\\captures\\cpu-samples.txt";
    CreateDirectoryW((Config::Get().root_dir + L"\\local\\captures").c_str(), nullptr);
    FILE* file = _wfopen(path.c_str(), L"w");
    if (file == nullptr) {
        LOG_WARN(kLog, "could not write the stacks to local\\captures\\cpu-samples.txt");
        return;
    }
    std::fprintf(file, "# %llu looks, %llu frames of %.2f ms; each line: looks, then the stack from where the "
                       "thread was to its callers\n",
                 g.looks, frames, frame_ms);
    for (size_t i = 0; i < stacks.size() && i < kStacksKept; ++i) {
        std::fprintf(file, "%u", stacks[i].first);
        const std::vector<u64>& stack = *stacks[i].second;
        for (size_t f = 0; f < stack.size(); ++f) {
            if (in_game(stack[f])) { // the game's code: its address, for a listing of the game's program
                std::fprintf(file, "%sgame:%#llx", f == 0 ? "\t" : " <- ", stack[f]);
            } else {
                std::fprintf(file, "%s%s", f == 0 ? "\t" : " <- ", names[names.Of(f == 0 ? stack[f] : stack[f] - 1)].c_str());
            }
        }
        std::fprintf(file, "\n");
    }
    std::fclose(file);
    LOG_INFO(kLog, "the %zu most frequent stacks are in local\\captures\\cpu-samples.txt",
             std::min(stacks.size(), kStacksKept));
}

} // namespace

void OnFrame() {
    if (Config::Get().cpu_samples == 0) {
        return;
    }
    if (g.helper == nullptr) {
        ULONG_PTR low = 0, high = 0;
        GetCurrentThreadStackLimits(&low, &high);
        g.stack_low = low;
        g.stack_high = high;
        g.helper = INVALID_HANDLE_VALUE;
        if (!DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &g.thread,
                             THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_LIMITED_INFORMATION, FALSE,
                             0)) {
            LOG_WARN(kLog, "the walker's thread could not be opened (error %lu): no looks", GetLastError());
            return;
        }
        const HANDLE helper = CreateThread(nullptr, 0, &HelperMain, nullptr, 0, nullptr);
        if (helper == nullptr) {
            LOG_WARN(kLog, "the helper thread could not be made (error %lu): no looks", GetLastError());
            return;
        }
        SetThreadPriority(helper, THREAD_PRIORITY_HIGHEST);
        g.helper = helper;
        Runtime::AddShutdownReport(&Report);
    }
    g.frames.fetch_add(1, std::memory_order_relaxed);
}

} // namespace Sampler
