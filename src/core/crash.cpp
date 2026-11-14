// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/runtime.h"

#include <atomic>
#include <cstdio>
#include <cstring>

#include <windows.h>

#include "base/log.h"
#include "core/addrspace.h"
#include "core/guest_thread.h"

// Declared here as well as in guest_thread.cpp (an internal interface of the core package).
namespace GuestThread::Internal {
struct Snapshot {
    u32 id;
    u32 os_id;
    void* handle;
    u64 stack_base;
    u64 stack_low;
    char name[32];
};
u32 TakeSnapshot(Snapshot* out, u32 capacity);
} // namespace GuestThread::Internal

// Fatal hardware exceptions are reported and end the process; they are never resumed. Game code
// uses the 128 bytes below its stack pointer, and Windows overwrites that area when it delivers
// an exception, so a game thread cannot safely continue after one. Game frames also have no
// Windows unwind information, so frame-based handlers above them are unreachable: that is why
// this is a vectored handler, which Windows calls before it looks at the stack.
namespace Crash {
namespace {

constexpr u32 kMaxListedAddresses = 40;
constexpr u64 kStackScanBytes = 64_KB;

const char* CodeName(DWORD code) {
    switch (code) {
    case EXCEPTION_ACCESS_VIOLATION:
        return "access violation";
    case EXCEPTION_IN_PAGE_ERROR:
        return "in-page error";
    case EXCEPTION_ILLEGAL_INSTRUCTION:
        return "illegal instruction";
    case EXCEPTION_PRIV_INSTRUCTION:
        return "privileged instruction";
    case EXCEPTION_INT_DIVIDE_BY_ZERO:
        return "integer divide by zero";
    case EXCEPTION_INT_OVERFLOW:
        return "integer overflow";
    case EXCEPTION_STACK_OVERFLOW:
        return "stack overflow";
    case EXCEPTION_BREAKPOINT:
        return "breakpoint";
    case EXCEPTION_DATATYPE_MISALIGNMENT:
        return "misaligned data";
    case EXCEPTION_FLT_DIVIDE_BY_ZERO:
        return "floating-point divide by zero";
    case EXCEPTION_FLT_INVALID_OPERATION:
        return "floating-point invalid operation";
    case EXCEPTION_ARRAY_BOUNDS_EXCEEDED:
        return "array bounds exceeded";
    default:
        return nullptr; // C++ exceptions, debugger notifications, anything else: not ours
    }
}

bool Readable(u64 addr, u64 size) {
    const u64 end = addr + size;
    if (end < addr) {
        return false;
    }
    while (addr < end) {
        MEMORY_BASIC_INFORMATION info;
        if (VirtualQuery(reinterpret_cast<void*>(addr), &info, sizeof(info)) == 0) {
            return false;
        }
        const DWORD protect = info.Protect & 0xFF;
        if (info.State != MEM_COMMIT || protect == PAGE_NOACCESS || protect == 0 ||
            (info.Protect & PAGE_GUARD) != 0) {
            return false;
        }
        addr = reinterpret_cast<u64>(info.BaseAddress) + info.RegionSize;
    }
    return true;
}

bool InGuestRange(u64 addr) {
    return (addr >= AddrSpace::kImageBase && addr < AddrSpace::kImageBase + AddrSpace::kImageSize) ||
           (addr >= AddrSpace::kRuntimeBase &&
            addr < AddrSpace::kRuntimeBase + AddrSpace::kRuntimeSize) ||
           (addr >= AddrSpace::kArenaBase && addr < AddrSpace::kArenaBase + AddrSpace::kArenaSize);
}

// True when `addr` lies in an executable segment of one of the game's modules.
bool InGameCode(u64 addr) {
    const Modules::Module* module = Modules::ByAddress(addr);
    if (module == nullptr) {
        return false;
    }
    const u64 offset = addr - module->base;
    for (const Loader::Segment& segment : module->image.segments) {
        if ((segment.flags & Loader::kPfExec) != 0 && offset >= segment.vaddr &&
            offset - segment.vaddr < segment.memsz) {
            return true;
        }
    }
    return false;
}

// True when the bytes before `addr` look like a call instruction, i.e. `addr` is plausibly a
// return address and not just a function pointer that happens to be on the stack.
bool FollowsCall(u64 addr) {
    if (!Readable(addr - 7, 7)) {
        return false;
    }
    const u8* p = reinterpret_cast<const u8*>(addr);
    if (p[-5] == 0xE8) {
        return true; // call rel32
    }
    // call r/m64 is FF /2: modrm with 010 in bits 3..5, in its 2, 3, 6 and 7 byte forms.
    for (const int back : {2, 3, 6, 7}) {
        if (p[-back] == 0xFF && (p[-back + 1] & 0x38) == 0x10) {
            return true;
        }
    }
    return false;
}

// Game module and offset, the runtime area, or the Windows module the address belongs to.
std::string DescribeAnywhere(u64 addr) {
    if (Modules::ByAddress(addr) != nullptr) {
        return Modules::Describe(addr);
    }
    char text[160];
    if (addr >= AddrSpace::kRuntimeBase && addr < AddrSpace::kRuntimeBase + AddrSpace::kRuntimeSize) {
        std::snprintf(text, sizeof(text), "0x%llx (runtime area: stubs, thread blocks)", addr);
        return text;
    }
    HMODULE module = nullptr;
    if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                               GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           reinterpret_cast<LPCWSTR>(addr), &module) &&
        module != nullptr) {
        char path[MAX_PATH];
        const DWORD length = GetModuleFileNameA(module, path, sizeof(path));
        const char* name = path;
        for (DWORD i = 0; i < length; ++i) {
            if (path[i] == '\\' || path[i] == '/') {
                name = path + i + 1;
            }
        }
        std::snprintf(text, sizeof(text), "%s+0x%llx (host)", length != 0 ? name : "?",
                      addr - reinterpret_cast<u64>(module));
        return text;
    }
    std::snprintf(text, sizeof(text), "0x%llx", addr);
    return text;
}

// Logs the words in `words` that point into game code. `first_addr` is the stack address of
// words[0], only for the listing.
void LogReturnAddresses(const u64* words, u32 count, u64 first_addr) {
    u32 listed = 0;
    for (u32 i = 0; i < count && listed < kMaxListedAddresses; ++i) {
        const u64 value = words[i];
        if (!InGameCode(value)) {
            continue;
        }
        LOG_ERROR("crash", "    [rsp+0x%05llx] %s%s", (first_addr + 8ull * i) - first_addr,
                  Modules::Describe(value).c_str(), FollowsCall(value) ? "  (after a call)" : "");
        ++listed;
    }
    if (listed == 0) {
        LOG_ERROR("crash", "    (no word on the scanned stack points into game code)");
    }
}

std::atomic<DWORD> g_reporting_thread{0};

[[noreturn]] void Report(EXCEPTION_POINTERS* info, const char* kind) {
    const EXCEPTION_RECORD* record = info->ExceptionRecord;
    const CONTEXT* c = info->ContextRecord;
    const DWORD code = record->ExceptionCode;
    const u64 rip = reinterpret_cast<u64>(record->ExceptionAddress);

    const GuestThread::Thread* thread = GuestThread::Current();
    char thread_text[80];
    if (thread != nullptr) {
        std::snprintf(thread_text, sizeof(thread_text), "guest thread %u \"%s\"",
                      GuestThread::Id(thread), GuestThread::Name(thread));
    } else {
        std::snprintf(thread_text, sizeof(thread_text), "host thread %lu", GetCurrentThreadId());
    }

    LOG_ERROR("crash", "================ CRASH ================");
    LOG_ERROR("crash", "%s (0x%08lx) on %s", kind, code, thread_text);
    LOG_ERROR("crash", "  at %s", DescribeAnywhere(rip).c_str());
    if ((code == EXCEPTION_ACCESS_VIOLATION || code == EXCEPTION_IN_PAGE_ERROR) &&
        record->NumberParameters >= 2) {
        const ULONG_PTR access = record->ExceptionInformation[0];
        const u64 target = record->ExceptionInformation[1];
        const char* what = access == 0 ? "reading" : access == 1 ? "writing" : "executing";
        LOG_ERROR("crash", "  while %s address 0x%llx%s", what, target,
                  target == ~0ull ? " (not a valid address: non-canonical pointer, misaligned "
                                    "SSE operand or a privileged instruction)"
                                  : "");
        if (Modules::ByAddress(target) != nullptr) {
            LOG_ERROR("crash", "  that address is %s", Modules::Describe(target).c_str());
        }
    }
    LOG_ERROR("crash", "  rax=%016llx rbx=%016llx rcx=%016llx rdx=%016llx", c->Rax, c->Rbx, c->Rcx,
              c->Rdx);
    LOG_ERROR("crash", "  rsi=%016llx rdi=%016llx rbp=%016llx rsp=%016llx", c->Rsi, c->Rdi, c->Rbp,
              c->Rsp);
    LOG_ERROR("crash", "  r8 =%016llx r9 =%016llx r10=%016llx r11=%016llx", c->R8, c->R9, c->R10,
              c->R11);
    LOG_ERROR("crash", "  r12=%016llx r13=%016llx r14=%016llx r15=%016llx", c->R12, c->R13, c->R14,
              c->R15);
    LOG_ERROR("crash", "  rip=%016llx eflags=%08lx", c->Rip, c->EFlags);

    if (Readable(c->Rip, 16)) {
        const u8* p = reinterpret_cast<const u8*>(c->Rip);
        LOG_ERROR("crash", "  code at rip: %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x "
                           "%02x %02x %02x %02x %02x",
                  p[0], p[1], p[2], p[3], p[4], p[5], p[6], p[7], p[8], p[9], p[10], p[11], p[12],
                  p[13], p[14], p[15]);
    }

    // Likely return addresses: every word between rsp and the top of the stack (at most 64 KiB)
    // that points into game code.
    const NT_TIB* tib = reinterpret_cast<const NT_TIB*>(NtCurrentTeb());
    const u64 stack_top = reinterpret_cast<u64>(tib->StackBase);
    u64 from = AlignUp(c->Rsp, 8);
    u64 to = stack_top;
    if (from >= to || !Readable(from, 8)) {
        LOG_ERROR("crash", "  rsp is outside this thread's stack (top 0x%llx): no stack scan",
                  stack_top);
    } else {
        if (to - from > kStackScanBytes) {
            to = from + kStackScanBytes;
        }
        LOG_ERROR("crash", "  stack words that point into game code (likely return addresses):");
        if (Readable(from, to - from)) {
            LogReturnAddresses(reinterpret_cast<const u64*>(from),
                               static_cast<u32>((to - from) / 8), from);
        }
    }
    Runtime::Shutdown(3, "crash: %s at %s", kind, DescribeAnywhere(rip).c_str());
}

// Decides whether the exception is ours to report, and makes sure only one thread reports.
LONG Handle(EXCEPTION_POINTERS* info, bool first_chance) {
    const DWORD code = info->ExceptionRecord->ExceptionCode;
    const char* kind = CodeName(code);
    if (kind == nullptr) {
        return EXCEPTION_CONTINUE_SEARCH;
    }
    if (first_chance) {
        // On a guest thread every such exception is fatal at once (see the top of the file). On
        // a host thread running host code, Windows' own handlers get their chance first; what
        // nobody handles comes back through the unhandled-exception filter.
        const u64 rip = reinterpret_cast<u64>(info->ExceptionRecord->ExceptionAddress);
        if (GuestThread::Current() == nullptr && !InGuestRange(rip)) {
            return EXCEPTION_CONTINUE_SEARCH;
        }
    }
    const DWORD self = GetCurrentThreadId();
    DWORD expected = 0;
    if (!g_reporting_thread.compare_exchange_strong(expected, self)) {
        if (expected == self) {
            // The report itself faulted: give up on it, keep what was written.
            Log::Flush();
            TerminateProcess(GetCurrentProcess(), 3);
        }
        Sleep(INFINITE); // another thread is reporting; the process ends when it is done
    }
    Report(info, kind);
}

LONG CALLBACK VectoredHandler(EXCEPTION_POINTERS* info) {
    return Handle(info, true);
}

LONG WINAPI UnhandledFilter(EXCEPTION_POINTERS* info) {
    return Handle(info, false);
}

} // namespace

void Install() {
    // No "program has stopped working" windows: this is a console program that reports itself.
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX);
    AddVectoredExceptionHandler(1, &VectoredHandler);
    SetUnhandledExceptionFilter(&UnhandledFilter);
}

void DumpGuestThreads() {
    using GuestThread::Internal::Snapshot;
    constexpr u32 kMaxThreads = 256;
    constexpr u32 kMaxWords = static_cast<u32>(kStackScanBytes / 8);
    // Static storage: the buffers are large and this must not allocate while another thread is
    // suspended (it could be holding the heap lock). One caller at a time.
    static SRWLOCK lock = SRWLOCK_INIT;
    static Snapshot threads[kMaxThreads];
    static u64 words[kMaxWords];

    AcquireSRWLockExclusive(&lock);
    const u32 count = GuestThread::Internal::TakeSnapshot(threads, kMaxThreads);
    LOG_INFO("crash", "---- %u guest thread(s) ----", count);
    for (u32 i = 0; i < count; ++i) {
        const Snapshot& t = threads[i];
        HANDLE handle = static_cast<HANDLE>(t.handle);
        if (t.os_id == GetCurrentThreadId()) {
            LOG_INFO("crash", "thread %u \"%s\": the thread writing this", t.id, t.name);
        } else if (handle == nullptr || SuspendThread(handle) == static_cast<DWORD>(-1)) {
            LOG_INFO("crash", "thread %u \"%s\": cannot be suspended (error %lu)", t.id, t.name,
                     GetLastError());
        } else {
            // Nothing between SuspendThread and ResumeThread logs or allocates.
            alignas(16) CONTEXT context{};
            context.ContextFlags = CONTEXT_CONTROL | CONTEXT_INTEGER;
            const bool have_context = GetThreadContext(handle, &context) != 0;
            u32 word_count = 0;
            u64 from = 0;
            if (have_context) {
                from = AlignUp(context.Rsp, 8);
                u64 to = t.stack_base;
                if (from < to && from >= t.stack_base - 1_GB) {
                    if (to - from > kStackScanBytes) {
                        to = from + kStackScanBytes;
                    }
                    if (Readable(from, to - from)) {
                        word_count = static_cast<u32>((to - from) / 8);
                        std::memcpy(words, reinterpret_cast<const void*>(from), word_count * 8ull);
                    }
                }
            }
            ResumeThread(handle);

            if (!have_context) {
                LOG_INFO("crash", "thread %u \"%s\": context not available", t.id, t.name);
            } else {
                LOG_INFO("crash", "thread %u \"%s\": rip %s  rsp 0x%llx", t.id, t.name,
                         DescribeAnywhere(context.Rip).c_str(), context.Rsp);
                u32 listed = 0;
                for (u32 w = 0; w < word_count && listed < 16; ++w) {
                    if (InGameCode(words[w]) && FollowsCall(words[w])) {
                        LOG_INFO("crash", "    [rsp+0x%05x] %s", w * 8,
                                 Modules::Describe(words[w]).c_str());
                        ++listed;
                    }
                }
            }
        }
        if (handle != nullptr) {
            CloseHandle(handle);
        }
    }
    ReleaseSRWLockExclusive(&lock);
}

} // namespace Crash
