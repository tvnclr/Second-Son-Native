// SPDX-License-Identifier: GPL-3.0-or-later
//
// libkernel: the small process-level services that do not belong to memory, threads, files or
// time.
//
//     sceKernelIsNeoMode                                 which console model the game runs on
//     __stack_chk_guard, __stack_chk_fail                the compiler's stack protector
//     __progname                                         the program's name, for the C library
//     _exit                                              end of the process
//     sceKernelDebugRaiseException (+ OnReleaseMode)     the C library's fatal error report
//     sceKernelPrintBacktraceWithModuleInfo              the C library's diagnostics
//     signal, sigprocmask, _sigprocmask, sigfillset,
//     sigreturn, _is_signal_return                       POSIX signals
//
// Signals: this program never delivers a signal to game code (a fault in game code is fatal and is
// reported by Crash). The functions keep the state the game sets, handlers and per-thread masks,
// so that what it reads back is consistent, and report success.

#include <cstring>
#include <mutex>

#include "base/log.h"
#include "base/types.h"
#include "core/guest_thread.h"
#include "core/modules.h"
#include "core/runtime.h"
#include "hle/hle.h"
#include "kernel/errors.h"

namespace {

using Kernel::SceError;

// Where the game called us from, as "file+offset". Must be used directly inside the PS4_ABI
// function (it reads that function's return address).
#define CALLER_DESCRIPTION() ::Modules::Describe(reinterpret_cast<u64>(__builtin_return_address(0)))

// ------------------------------------------------------------------------------------------------
// Console model
// ------------------------------------------------------------------------------------------------

// int sceKernelIsNeoMode(void)
// 1 when the game runs on a PS4 Pro in its enhanced mode, 0 on a base console. This port presents
// a base PS4, the model the game's 1.07 code paths were made for.
PS4_ABI s32 sceKernelIsNeoMode() {
    LOG_DEBUG("kernel.misc", "sceKernelIsNeoMode() = 0 (base console)");
    return 0;
}
HLE_FUNCTION("libkernel", "sceKernelIsNeoMode", sceKernelIsNeoMode);

// ------------------------------------------------------------------------------------------------
// Stack protector
// ------------------------------------------------------------------------------------------------

// Functions compiled with the stack protector copy this value next to their return address on
// entry and compare it on exit. Any value works as long as it never changes while the game runs;
// the low byte is zero so that a string copy running over it stops there.
u64 g_stack_chk_guard = 0x9D3A5E7C1B4F2600ull;
HLE_DATA("libkernel", "__stack_chk_guard", g_stack_chk_guard);

// void __stack_chk_fail(void)
// Called by a function that found its copy of the guard changed: its stack frame was overwritten.
// There is no way to continue; the run ends with the place that detected it.
[[noreturn]] PS4_ABI void StackChkFail() {
    const std::string caller = CALLER_DESCRIPTION();
    LOG_ERROR("kernel.misc", "__stack_chk_fail: stack frame overwritten, detected at %s", caller.c_str());
    Runtime::Shutdown(1, "game stack corruption detected by the stack protector at %s", caller.c_str());
}
HLE_FUNCTION("libkernel", "__stack_chk_fail", StackChkFail);

// ------------------------------------------------------------------------------------------------
// Program name, exit, fatal errors
// ------------------------------------------------------------------------------------------------

// const char* __progname: the C library prints it in front of some diagnostics.
const char* g_progname = "eboot.bin";
HLE_DATA("libkernel", "__progname", g_progname);

// void _exit(int status)
// Ends the process at once (the C library calls it after running its exit handlers).
[[noreturn]] PS4_ABI void KernelExit(s32 status) {
    const std::string caller = CALLER_DESCRIPTION();
    LOG_INFO("kernel.misc", "_exit(%d) called from %s", status, caller.c_str());
    Runtime::Shutdown(status, "the game ended itself: _exit(%d) from %s", status, caller.c_str());
}
HLE_FUNCTION("libkernel", "_exit", KernelExit);

// What a code passed to the debug-raise functions means, where the game's own code shows it.
const char* DebugRaiseMeaning(u32 code) {
    switch (code) {
    case 0xA0020013:
        return "the game's C library could not initialise its heap";
    default:
        // 0xA0020001..0xA0020007 are other fatal conditions of libc.prx (abort and exit paths);
        // which is which was not established.
        return (code & 0xFFFF0000) == 0xA0020000 ? "fatal condition reported by the game's C library" : "unknown code";
    }
}

// Common body of the two debug-raise functions. On a PS4 they stop the process with an exception
// carrying `code` (a development kit breaks into the debugger). Here the run ends.
s32 DebugRaise(const char* function, u32 code, s64 reserved, const std::string& caller) {
    LOG_ERROR("kernel.misc", "%s(code %#x, %#llx) called from %s: %s", function, code,
              static_cast<unsigned long long>(reserved), caller.c_str(), DebugRaiseMeaning(code));
    if (reserved != 0) {
        // The second argument must be zero; the PS4 rejects the call and returns to the game.
        LOG_WARN("kernel.misc", "%s: second argument is not zero, call rejected", function);
        return SceError(Kernel::kEINVAL);
    }
    Runtime::Shutdown(1, "the game raised a fatal error: %s(%#x) from %s (%s)", function, code, caller.c_str(),
                      DebugRaiseMeaning(code));
}

// int sceKernelDebugRaiseException(uint32_t code, int64_t reserved)
PS4_ABI s32 sceKernelDebugRaiseException(u32 code, s64 reserved) {
    return DebugRaise("sceKernelDebugRaiseException", code, reserved, CALLER_DESCRIPTION());
}
HLE_FUNCTION("libkernel", "sceKernelDebugRaiseException", sceKernelDebugRaiseException);

// int sceKernelDebugRaiseExceptionOnReleaseMode(uint32_t code, int64_t reserved)
// Same report, used by the C library on paths that exist in release builds too (abort, exit).
PS4_ABI s32 sceKernelDebugRaiseExceptionOnReleaseMode(u32 code, s64 reserved) {
    return DebugRaise("sceKernelDebugRaiseExceptionOnReleaseMode", code, reserved, CALLER_DESCRIPTION());
}
HLE_FUNCTION("libkernel", "sceKernelDebugRaiseExceptionOnReleaseMode", sceKernelDebugRaiseExceptionOnReleaseMode);

// void sceKernelPrintBacktraceWithModuleInfo(const char* tag)
// Prints the call stack of the calling thread, each line prefixed with "[tag]" (libc.prx passes
// "SceLibc" from its heap diagnostics). Not covered: only the direct caller is printed, the stack
// is not walked.
PS4_ABI void sceKernelPrintBacktraceWithModuleInfo(const char* tag) {
    const std::string caller = CALLER_DESCRIPTION();
    char shown[64] = "?";
    if (tag != nullptr) {
        std::strncpy(shown, tag, sizeof(shown) - 1);
        shown[sizeof(shown) - 1] = '\0';
    }
    const GuestThread::Thread* thread = GuestThread::Current();
    LOG_WARN("kernel.misc", "[%s] backtrace requested by %s on thread \"%s\": only the caller is known, the stack is not walked",
             shown, caller.c_str(), thread != nullptr ? GuestThread::Name(thread) : "(host)");
}
HLE_FUNCTION("libkernel", "sceKernelPrintBacktraceWithModuleInfo", sceKernelPrintBacktraceWithModuleInfo);

// ------------------------------------------------------------------------------------------------
// Signals
// ------------------------------------------------------------------------------------------------

constexpr s32 kMaxSignal = 128;
constexpr s32 kSigKill = 9;
constexpr s32 kSigStop = 17;

// sigset_t: one bit per signal, signal n in bit (n - 1).
struct SigSet {
    u32 bits[4];
};
static_assert(sizeof(SigSet) == 16);

// Values of the `how` argument of sigprocmask.
constexpr s32 kSigBlock = 1;
constexpr s32 kSigUnblock = 2;
constexpr s32 kSigSetMask = 3;

// A handler as the game passes it: a function address, or one of these.
constexpr u64 kSigDfl = 0;
constexpr u64 kSigIgn = 1;
constexpr u64 kSigErr = ~0ull;

const char* SignalName(s32 sig) {
    static const char* const kNames[] = {"",        "SIGHUP",  "SIGINT",  "SIGQUIT", "SIGILL",  "SIGTRAP",
                                         "SIGABRT", "SIGEMT",  "SIGFPE",  "SIGKILL", "SIGBUS",  "SIGSEGV",
                                         "SIGSYS",  "SIGPIPE", "SIGALRM", "SIGTERM", "SIGURG",  "SIGSTOP"};
    return sig >= 1 && sig < static_cast<s32>(sizeof(kNames) / sizeof(kNames[0])) ? kNames[sig] : "signal";
}

std::mutex g_handlers_mutex;
u64 g_handlers[kMaxSignal + 1] = {}; // index = signal number; all start as SIG_DFL

thread_local SigSet t_signal_mask = {};

void ClearUnblockable(SigSet* set) {
    set->bits[(kSigKill - 1) >> 5] &= ~(1u << ((kSigKill - 1) & 31));
    set->bits[(kSigStop - 1) >> 5] &= ~(1u << ((kSigStop - 1) & 31));
}

// sig_t signal(int sig, sig_t handler)
// Installs a handler and returns the previous one; SIG_ERR and EINVAL for a signal number that
// does not exist or for an attempt to catch or ignore SIGKILL / SIGSTOP. The handler is recorded
// and never called.
PS4_ABI u64 KernelSignal(s32 sig, u64 handler) {
    if (sig < 1 || sig > kMaxSignal || ((sig == kSigKill || sig == kSigStop) && handler != kSigDfl)) {
        LOG_WARN("kernel.signal", "signal(%d, %#llx): invalid request", sig, static_cast<unsigned long long>(handler));
        *GuestThread::Errno() = Kernel::kEINVAL;
        return kSigErr;
    }
    u64 previous;
    {
        std::lock_guard lock(g_handlers_mutex);
        previous = g_handlers[sig];
        g_handlers[sig] = handler;
    }
    const std::string where = handler > kSigIgn ? Modules::Describe(handler) : std::string(handler == kSigDfl ? "SIG_DFL" : "SIG_IGN");
    LOG_INFO("kernel.signal", "signal(%d %s) handler set to %s (recorded; signals are never delivered)", sig,
             SignalName(sig), where.c_str());
    return previous;
}
HLE_FUNCTION("libkernel", "signal", KernelSignal);

// int sigprocmask(int how, const sigset_t* set, sigset_t* old)
// Changes the calling thread's set of blocked signals and / or returns the previous one. The mask
// is kept per thread so that save and restore pairs (the C library's setjmp / longjmp and its
// locking code) read back what they stored.
s32 ChangeSignalMask(const char* function, s32 how, const SigSet* set, SigSet* old) {
    SigSet& mask = t_signal_mask;
    const SigSet previous = mask;
    if (set != nullptr) {
        switch (how) {
        case kSigBlock:
            for (int i = 0; i < 4; ++i)
                mask.bits[i] |= set->bits[i];
            break;
        case kSigUnblock:
            for (int i = 0; i < 4; ++i)
                mask.bits[i] &= ~set->bits[i];
            break;
        case kSigSetMask:
            mask = *set;
            break;
        default:
            LOG_WARN("kernel.signal", "%s: unknown operation %d", function, how);
            *GuestThread::Errno() = Kernel::kEINVAL;
            return -1;
        }
        ClearUnblockable(&mask);
    }
    if (old != nullptr)
        *old = previous;
    LOG_TRACE("kernel.signal", "%s(how %d, set %p, old %p): mask %08x %08x %08x %08x", function, how,
              static_cast<const void*>(set), static_cast<void*>(old), mask.bits[0], mask.bits[1], mask.bits[2],
              mask.bits[3]);
    return 0;
}

PS4_ABI s32 KernelSigprocmask(s32 how, const SigSet* set, SigSet* old) {
    return ChangeSignalMask("sigprocmask", how, set, old);
}
HLE_FUNCTION("libkernel", "sigprocmask", KernelSigprocmask);

// int _sigprocmask(int how, const sigset_t* set, sigset_t* old)
// The same call under the name the C library uses internally (setjmp stores the mask with it,
// longjmp restores it).
PS4_ABI s32 KernelSigprocmaskInternal(s32 how, const SigSet* set, SigSet* old) {
    return ChangeSignalMask("_sigprocmask", how, set, old);
}
HLE_FUNCTION("libkernel", "_sigprocmask", KernelSigprocmaskInternal);

// int sigfillset(sigset_t* set)
// Makes `set` contain every signal.
PS4_ABI s32 KernelSigfillset(SigSet* set) {
    if (set == nullptr) {
        LOG_WARN("kernel.signal", "sigfillset: null pointer");
        *GuestThread::Errno() = Kernel::kEINVAL;
        return -1;
    }
    for (u32& word : set->bits)
        word = ~0u;
    return 0;
}
HLE_FUNCTION("libkernel", "sigfillset", KernelSigfillset);

// int sigreturn(const ucontext_t* context)
// Resumes the code a signal interrupted, from the context the kernel saved for the handler; it
// only returns on failure. No signal is ever delivered here, so no such context can exist: the
// call fails with EINVAL (libc.prx reaches it from its unwinder and aborts afterwards).
PS4_ABI s32 KernelSigreturn(const void* context) {
    const std::string caller = CALLER_DESCRIPTION();
    LOG_WARN("kernel.signal", "sigreturn(%p) called from %s: no signal was delivered, failing with EINVAL", context,
             caller.c_str());
    *GuestThread::Errno() = Kernel::kEINVAL;
    return -1;
}
HLE_FUNCTION("libkernel", "sigreturn", KernelSigreturn);

// int _is_signal_return(void* address)
// The C library's unwinder asks whether a return address lies in the kernel's signal trampoline
// (non-zero answers name the kind of signal frame). No signal frames exist here: always 0.
PS4_ABI s32 KernelIsSignalReturn(u64 address) {
    LOG_TRACE("kernel.signal", "_is_signal_return(%#llx) = 0", static_cast<unsigned long long>(address));
    return 0;
}
HLE_FUNCTION("libkernel", "_is_signal_return", KernelIsSignalReturn);

} // namespace
