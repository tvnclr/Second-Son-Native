// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/guest_thread.h"

#include <atomic>
#include <cstdio>
#include <cstring>
#include <vector>

#include <windows.h>

#include "base/log.h"
#include "core/tls.h"

// Facts this file rests on:
//
// * PS4 code does not probe its stack: a function that needs a large frame just moves rsp. On
//   Windows a stack normally grows one guard page at a time, and a jump over the guard page is an
//   access violation. So a guest thread's stack is committed in full before game code runs:
//   CreateThread is asked to commit the whole size up front (its size argument is the commit size
//   unless STACK_SIZE_PARAM_IS_A_RESERVATION is given), and the thread checks the result.
// * The PS4 (FreeBSD/amd64) starts every thread with the x87 control word 0x037F (64-bit
//   precision, all exceptions masked) and MXCSR 0x1F80. Windows starts threads with 0x027F
//   (53-bit precision) and the same MXCSR, so only the x87 word is changed.
namespace GuestThread {

struct Thread {
    u32 id = 0;
    char name[32] = {};
    HANDLE handle = nullptr; // our own handle to the Windows thread
    DWORD os_id = 0;
    Entry entry = nullptr;
    void* arg = nullptr;
    void* result = nullptr;
    void* tp = nullptr;        // thread pointer of the game's thread-local block
    void* user_data = nullptr; // for the layer above (the pthread object)
    s32 errno_value = 0;
    u64 stack_requested = 0;
    u64 stack_base = 0;        // highest address
    u64 stack_low = 0;         // lowest committed, usable address
    bool adopted = false;
    // Lifetime, protected by the registry lock. The record is freed when the thread has ended
    // and has been joined or detached.
    bool finished = false;
    bool detached = false;
    bool join_started = false;
};

namespace {

constexpr u64 kDefaultStackSize = 2_MB;
constexpr u64 kStackSlack = 128_KB;     // on top of what was asked: our own frames below the entry
constexpr ULONG kStackGuarantee = 64_KB; // kept free by Windows so a stack overflow can be reported
constexpr u64 kStackFloorMargin = 32_KB; // never touched: Windows' own guard pages live there
constexpr u32 kTebDeallocationStack = 0x1478; // TEB field: lowest address of the stack reservation
constexpr u16 kPs4X87ControlWord = 0x037F;

struct Registry {
    SRWLOCK lock = SRWLOCK_INIT;
    std::vector<Thread*> running;
    std::atomic<u32> next_id{1};
};

Registry& GetRegistry() {
    static Registry* registry = new Registry;
    return *registry;
}

thread_local Thread* tl_current = nullptr;
thread_local s32 tl_host_errno = 0; // errno cell of host threads that call into shared code

void CopyName(Thread* t, const char* name) {
    std::snprintf(t->name, sizeof(t->name), "%s", name != nullptr ? name : "");
}

void PublishName(const Thread* t) {
    // Shows up in debuggers and in tools that list threads.
    wchar_t wide[48];
    std::swprintf(wide, std::size(wide), L"guest %u %hs", t->id, t->name);
    SetThreadDescription(t->handle != nullptr ? t->handle : GetCurrentThread(), wide);
}

// Makes sure the calling thread's stack is committed from where it is now down to `wanted_low`
// (or as far as the reservation allows) and returns the lowest usable address. Pages that are
// not committed yet are touched one by one, top to bottom: each touch hits the guard page, which
// Windows answers in the kernel by committing it and moving the guard down. No exception reaches
// user mode.
u64 CommitStackDownTo(u64 wanted_low) {
    const u8* teb = reinterpret_cast<const u8*>(NtCurrentTeb());
    u64 reservation_low;
    std::memcpy(&reservation_low, teb + kTebDeallocationStack, sizeof(reservation_low));
    const u64 floor = reservation_low + kStackGuarantee + kStackFloorMargin;
    if (wanted_low < floor) {
        wanted_low = floor;
    }
    volatile u8 marker = 0;
    u64 cursor = AlignDown(reinterpret_cast<u64>(&marker), 0x1000);
    while (cursor > wanted_low) {
        MEMORY_BASIC_INFORMATION info;
        if (VirtualQuery(reinterpret_cast<void*>(cursor - 1), &info, sizeof(info)) == 0) {
            break;
        }
        u64 region_low = reinterpret_cast<u64>(info.BaseAddress);
        if (region_low < wanted_low) {
            region_low = AlignUp(wanted_low, 0x1000);
        }
        const bool usable = info.State == MEM_COMMIT && (info.Protect & PAGE_GUARD) == 0;
        if (!usable) {
            for (u64 page = cursor - 0x1000; page >= region_low; page -= 0x1000) {
                marker = *reinterpret_cast<volatile u8*>(page);
            }
        }
        if (region_low >= cursor) {
            break;
        }
        cursor = region_low;
    }
    return cursor;
}

// Per-thread set-up shared by created and adopted threads; runs on the thread itself.
void PrepareCurrentThread(Thread* t) {
    const NT_TIB* tib = reinterpret_cast<const NT_TIB*>(NtCurrentTeb());
    t->stack_base = reinterpret_cast<u64>(tib->StackBase);

    ULONG guarantee = kStackGuarantee;
    if (!SetThreadStackGuarantee(&guarantee)) {
        LOG_DEBUG("thread", "SetThreadStackGuarantee failed (error %lu)", GetLastError());
    }
    // An adopted thread has whatever stack the host gave it: commit all of it.
    const u64 wanted_low = t->adopted ? 0 : t->stack_base - t->stack_requested - kStackSlack / 2;
    t->stack_low = CommitStackDownTo(wanted_low);
    if (!t->adopted && t->stack_base - t->stack_low < t->stack_requested) {
        LOG_WARN("thread", "thread %u \"%s\": only 0x%llx bytes of stack could be committed "
                           "(0x%llx asked)",
                 t->id, t->name, t->stack_base - t->stack_low, t->stack_requested);
    }

    u16 control_word = kPs4X87ControlWord;
    __asm__ volatile("fldcw %0" : : "m"(control_word));

    PublishName(t);
}

void RemoveRunning(Registry& registry, Thread* t) {
    for (size_t i = 0; i < registry.running.size(); ++i) {
        if (registry.running[i] == t) {
            registry.running[i] = registry.running.back();
            registry.running.pop_back();
            return;
        }
    }
}

void Free(Thread* t) {
    if (t->handle != nullptr) {
        CloseHandle(t->handle);
    }
    delete t;
}

// The end of a guest thread, on the thread itself: no game code runs after this.
void Finish(Thread* t, void* result) {
    LOG_DEBUG("thread", "thread %u \"%s\" ended (result %p)", t->id, t->name, result);
    t->result = result;
    Tls::SetThreadPointer(nullptr);
    if (t->tp != nullptr) {
        Tls::DestroyThreadBlock(t->tp);
        t->tp = nullptr;
    }
    tl_current = nullptr;

    Registry& registry = GetRegistry();
    AcquireSRWLockExclusive(&registry.lock);
    RemoveRunning(registry, t);
    t->finished = true;
    const bool free_now = t->detached;
    ReleaseSRWLockExclusive(&registry.lock);
    if (free_now) {
        Free(t);
    }
}

DWORD WINAPI ThreadMain(void* parameter) {
    Thread* t = static_cast<Thread*>(parameter);
    tl_current = t;
    PrepareCurrentThread(t);
    t->tp = Tls::CreateThreadBlock();
    if (t->tp == nullptr) {
        LOG_ERROR("thread", "thread %u \"%s\" cannot run: no thread-local block", t->id, t->name);
        Finish(t, nullptr);
        return 1;
    }
    Tls::SetThreadPointer(t->tp);
    LOG_DEBUG("thread", "thread %u \"%s\" starts at %p(%p), stack 0x%llx..0x%llx, tp %p", t->id,
              t->name, reinterpret_cast<void*>(t->entry), t->arg, t->stack_low, t->stack_base,
              t->tp);
    void* result = t->entry(t->arg); // into the game, through the System V convention
    Finish(t, result);
    return 0;
}

} // namespace

Thread* Create(const Params& params, std::string* error) {
    if (params.entry == nullptr) {
        if (error != nullptr) {
            *error = "thread without an entry function";
        }
        return nullptr;
    }
    Registry& registry = GetRegistry();
    Thread* t = new Thread;
    t->id = registry.next_id.fetch_add(1);
    CopyName(t, params.name);
    t->entry = params.entry;
    t->arg = params.arg;
    t->stack_requested = AlignUp(params.stack_size != 0 ? params.stack_size : kDefaultStackSize,
                                 64_KB);

    AcquireSRWLockExclusive(&registry.lock);
    registry.running.push_back(t);
    ReleaseSRWLockExclusive(&registry.lock);

    // The size argument is the amount committed at once; Windows rounds the reservation up to the
    // next megabyte, and the slack keeps the two apart so there is room for the guard pages.
    const SIZE_T commit = static_cast<SIZE_T>(t->stack_requested + kStackSlack);
    t->handle = CreateThread(nullptr, commit, &ThreadMain, t, CREATE_SUSPENDED, &t->os_id);
    if (t->handle == nullptr) {
        const DWORD code = GetLastError();
        AcquireSRWLockExclusive(&registry.lock);
        RemoveRunning(registry, t);
        ReleaseSRWLockExclusive(&registry.lock);
        if (error != nullptr) {
            *error = "CreateThread failed with error " + std::to_string(code) + " (stack of " +
                     std::to_string(commit) + " bytes)";
        }
        delete t;
        return nullptr;
    }
    ResumeThread(t->handle);
    return t;
}

Thread* AdoptCurrent(const char* name) {
    if (tl_current != nullptr) {
        return tl_current;
    }
    Registry& registry = GetRegistry();
    Thread* t = new Thread;
    t->id = registry.next_id.fetch_add(1);
    CopyName(t, name);
    t->adopted = true;
    t->os_id = GetCurrentThreadId();
    if (!DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &t->handle,
                         0, FALSE, DUPLICATE_SAME_ACCESS)) {
        t->handle = nullptr;
    }
    PrepareCurrentThread(t);
    t->tp = Tls::CreateThreadBlock();
    if (t->tp == nullptr) {
        LOG_ERROR("thread", "cannot adopt the calling thread: no thread-local block");
        Free(t);
        return nullptr;
    }
    Tls::SetThreadPointer(t->tp);
    tl_current = t;
    AcquireSRWLockExclusive(&registry.lock);
    registry.running.push_back(t);
    ReleaseSRWLockExclusive(&registry.lock);
    LOG_DEBUG("thread", "thread %u \"%s\" adopted, stack 0x%llx..0x%llx, tp %p", t->id, t->name,
              t->stack_low, t->stack_base, t->tp);
    return t;
}

Thread* Current() {
    return tl_current;
}

u32 Id(const Thread* t) {
    return t != nullptr ? t->id : 0;
}

const char* Name(const Thread* t) {
    return t != nullptr ? t->name : "";
}

void SetName(Thread* t, const char* name) {
    if (t == nullptr) {
        return;
    }
    CopyName(t, name);
    PublishName(t);
}

bool Join(Thread* t, void** result) {
    if (t == nullptr || t == tl_current) {
        return false; // joining oneself would never return
    }
    Registry& registry = GetRegistry();
    AcquireSRWLockExclusive(&registry.lock);
    const bool allowed = !t->detached && !t->join_started;
    if (allowed) {
        t->join_started = true;
    }
    ReleaseSRWLockExclusive(&registry.lock);
    if (!allowed) {
        return false;
    }
    // The Windows thread object is signalled only when the thread is completely gone, which is
    // after Finish() stored the result.
    WaitForSingleObject(t->handle, INFINITE);
    if (result != nullptr) {
        *result = t->result;
    }
    Free(t);
    return true;
}

void Detach(Thread* t) {
    if (t == nullptr) {
        return;
    }
    Registry& registry = GetRegistry();
    AcquireSRWLockExclusive(&registry.lock);
    const bool free_now = t->finished && !t->detached && !t->join_started;
    if (!t->join_started) {
        t->detached = true;
    }
    ReleaseSRWLockExclusive(&registry.lock);
    if (free_now) {
        Free(t);
    }
}

void Exit(void* result) {
    Thread* t = tl_current;
    if (t == nullptr) {
        LOG_ERROR("thread", "GuestThread::Exit on a thread that is not a guest thread");
    } else {
        Finish(t, result);
    }
    // The frames of the game (and ours) below this point are abandoned, not unwound: nothing in
    // ThreadMain owns anything, and game frames have no Windows unwind information anyway.
    ExitThread(0);
}

s32* Errno() {
    Thread* t = tl_current;
    return t != nullptr ? &t->errno_value : &tl_host_errno;
}

void*& UserData(Thread* t) {
    return t->user_data;
}

void* NativeHandle(Thread* t) {
    return t != nullptr ? t->handle : nullptr;
}

u64 StackBase(const Thread* t) {
    return t != nullptr ? t->stack_base : 0;
}

u64 StackSize(const Thread* t) {
    return t != nullptr ? t->stack_base - t->stack_low : 0;
}

// For the crash reporter (core/crash.cpp declares it itself): the guest threads that are running
// right now. Each entry carries a duplicated thread handle that the caller closes. Does not
// allocate, so it is usable from a thread that must not touch the heap.
namespace Internal {
struct Snapshot {
    u32 id;
    u32 os_id;
    void* handle;
    u64 stack_base;
    u64 stack_low;
    char name[32];
};

u32 TakeSnapshot(Snapshot* out, u32 capacity) {
    Registry& registry = GetRegistry();
    u32 count = 0;
    AcquireSRWLockShared(&registry.lock);
    for (const Thread* t : registry.running) {
        if (count == capacity) {
            break;
        }
        Snapshot& s = out[count];
        s.id = t->id;
        s.os_id = t->os_id;
        s.stack_base = t->stack_base;
        s.stack_low = t->stack_low;
        std::memcpy(s.name, t->name, sizeof(s.name));
        s.handle = nullptr;
        if (t->handle == nullptr ||
            !DuplicateHandle(GetCurrentProcess(), t->handle, GetCurrentProcess(),
                             reinterpret_cast<HANDLE*>(&s.handle), 0, FALSE,
                             DUPLICATE_SAME_ACCESS)) {
            s.handle = nullptr;
        }
        ++count;
    }
    ReleaseSRWLockShared(&registry.lock);
    return count;
}
} // namespace Internal

} // namespace GuestThread
