// SPDX-License-Identifier: GPL-3.0-or-later
//
// PS4 threads: scePthread* / pthread_* threads, thread attributes, mutexes, condition variables,
// read-write locks, once controls and thread-specific keys.
//
// What the game sees (facts of the PS4's thread library, a descendant of FreeBSD's libthr):
//
//  - ScePthread is a pointer to the thread's record; the game stores and compares it.
//  - ScePthreadAttr, ScePthreadMutexattr are pointers filled by their Init function and freed
//    (and set to null) by Destroy.
//  - ScePthreadMutex, ScePthreadCond, ScePthreadRwlock are pointers too, and the pointer value is
//    part of the interface: 0 means "statically initialised, create me on first use" (for a mutex
//    1 means the same with the adaptive type), and a small non-zero value marks a destroyed
//    object (2 for a mutex, 1 for the others). The game's libc and the engine lock objects that
//    were never passed to Init, from several threads at once, so the first use must be atomic.
//  - The game's libc reaches into the mutex record: after scePthreadMutexInit it sets bit 0x100 in
//    the 32-bit word at offset 0x20 ("or dword [mutex+0x20], 0x100", three places in libc.prx).
//    That word holds the mutex type in its low byte. Mutex below keeps that word there.
//  - scePthread* functions return 0 or 0x80020000 | errno; pthread_* functions return 0 or the
//    plain errno. Neither family touches the thread's errno cell.
//
// Not covered here (the game does not import it): cancellation, cleanup handlers, timed mutex
// and rwlock waits, condition and rwlock attributes, user-supplied stacks, suspend / resume.

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>
#include <string>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <intrin.h>

#include "base/log.h"
#include "base/types.h"
#include "core/guest_thread.h"
#include "hle/hle.h"
#include "kernel/errors.h"
#include "kernel/sync_internal.h"

namespace Kernel::Sync {
namespace {

constexpr const char* kLog = "kernel.thread";

// ---------------------------------------------------------------------------------------------
// The calling thread and the list of live threads
// ---------------------------------------------------------------------------------------------

thread_local Pthread* t_self = nullptr;

Lock g_threads_lock; // guards the list; taken before a thread's own lock, never after
Pthread* g_threads_head = nullptr;
std::atomic<u32> g_thread_counter{0};

void CopyName(char (&dst)[32], const char* src) {
    std::memset(dst, 0, sizeof(dst));
    if (src != nullptr) {
        std::strncpy(dst, src, sizeof(dst) - 1);
    }
}

void LinkThread(Pthread* p) {
    Guard guard(g_threads_lock);
    p->previous = nullptr;
    p->next = g_threads_head;
    if (g_threads_head != nullptr) {
        g_threads_head->previous = p;
    }
    g_threads_head = p;
}

// Takes the thread out of the list and frees its record. A caller that found the thread before
// it left the list still holds the thread's lock; wait for it.
void UnlinkAndFree(Pthread* p) {
    {
        Guard guard(g_threads_lock);
        if (p->previous != nullptr) {
            p->previous->next = p->next;
        } else if (g_threads_head == p) {
            g_threads_head = p->next;
        }
        if (p->next != nullptr) {
            p->next->previous = p->previous;
        }
        p->next = p->previous = nullptr;
    }
    p->lock.lock();
    p->lock.unlock();
    p->magic = 0;
    delete[] p->keys;
    delete p;
}

// True when `p` is a live thread; returns with p->lock held. A handle the game kept after the
// thread was joined (or a detached thread ended) is not found, as on the PS4 (ESRCH).
bool FindAndLock(Pthread* p) {
    Guard guard(g_threads_lock);
    for (Pthread* q = g_threads_head; q != nullptr; q = q->next) {
        if (q == p) {
            p->lock.lock();
            return true;
        }
    }
    return false;
}

// A thread that did not come from scePthreadCreate asks for its record: the game's main thread,
// or a host thread of ours that calls a PS4 function. It gets a record that behaves like a
// detached thread with default attributes.
Pthread* AdoptCurrentThread() {
    GuestThread::Thread* gt = GuestThread::Current();
    if (gt != nullptr) {
        if (void* existing = GuestThread::UserData(gt); existing != nullptr) {
            t_self = static_cast<Pthread*>(existing);
            return t_self;
        }
    }
    Pthread* p = new (std::nothrow) Pthread;
    if (p == nullptr) {
        LOG_ERROR(kLog, "out of memory creating a thread record");
        std::abort();
    }
    p->adopted = true;
    p->detached = true;
    p->gt = gt;
    CopyName(p->name, gt != nullptr ? GuestThread::Name(gt) : "host");
    if (gt != nullptr) {
        GuestThread::UserData(gt) = p;
    }
    LinkThread(p);
    t_self = p;
    LOG_DEBUG(kLog, "adopted thread \"%s\" as pthread %p", p->name, static_cast<void*>(p));
    return p;
}

} // namespace

Pthread* Self() {
    Pthread* p = t_self;
    if (p != nullptr) [[likely]] {
        return p;
    }
    return AdoptCurrentThread();
}

namespace {

// ---------------------------------------------------------------------------------------------
// Priority and affinity on the host
// ---------------------------------------------------------------------------------------------

// PS4 priorities run from 256 (most urgent) to 767, default 700; time-sharing threads use
// 768..959. Windows has seven levels per process class; we use the five that cannot starve the
// rest of the system and keep the PS4 number in the record for the getters.
int HostPriorityFor(s32 priority) {
    if (priority < 400) {
        return THREAD_PRIORITY_HIGHEST;
    }
    if (priority < kPrioDefault) {
        return THREAD_PRIORITY_ABOVE_NORMAL;
    }
    if (priority == kPrioDefault) {
        return THREAD_PRIORITY_NORMAL;
    }
    if (priority <= kPrioLowest) {
        return THREAD_PRIORITY_BELOW_NORMAL;
    }
    return THREAD_PRIORITY_LOWEST;
}

// Host processors for a PS4 core mask. The host's processors (those this process may use) are
// split into eight consecutive groups, one per PS4 core, so two threads the game pinned to
// different cores never share a host processor. A mask naming all eight cores, and any mask on a
// host with fewer than eight processors, means "no restriction".
u64 HostAffinityFor(u64 ps4_mask) {
    DWORD_PTR process_mask = 0;
    DWORD_PTR system_mask = 0;
    if (!GetProcessAffinityMask(GetCurrentProcess(), &process_mask, &system_mask) ||
        process_mask == 0) {
        return 0;
    }
    u8 cpus[64];
    u32 count = 0;
    for (u32 bit = 0; bit < 64; ++bit) {
        if ((static_cast<u64>(process_mask) >> bit) & 1) {
            cpus[count++] = static_cast<u8>(bit);
        }
    }
    const u64 cores = ps4_mask & kAllCoresMask;
    if (count < 8 || cores == kAllCoresMask || cores == 0) {
        return static_cast<u64>(process_mask);
    }
    u64 host = 0;
    for (u32 core = 0; core < 8; ++core) {
        if (((cores >> core) & 1) == 0) {
            continue;
        }
        for (u32 k = core * count / 8; k < (core + 1) * count / 8; ++k) {
            host |= 1ull << cpus[k];
        }
    }
    return host;
}

// Both need p->lock held and do nothing for a thread that is not running on a host thread of
// GuestThread's.
void ApplyPriority(Pthread* p) {
    if (p->gt == nullptr) {
        return;
    }
    void* handle = GuestThread::NativeHandle(p->gt);
    if (handle == nullptr) {
        return;
    }
    if (!SetThreadPriority(static_cast<HANDLE>(handle), HostPriorityFor(p->attr.priority))) {
        LOG_WARN(kLog, "SetThreadPriority failed for \"%s\" (priority %d, error %lu)", p->name,
                 p->attr.priority, GetLastError());
    }
}

void ApplyAffinity(Pthread* p) {
    if (p->gt == nullptr || !p->attr.affinity_set) {
        return;
    }
    void* handle = GuestThread::NativeHandle(p->gt);
    const u64 host_mask = HostAffinityFor(p->attr.affinity);
    if (handle == nullptr || host_mask == 0) {
        return;
    }
    if (!SetThreadAffinityMask(static_cast<HANDLE>(handle), static_cast<DWORD_PTR>(host_mask))) {
        LOG_WARN(kLog, "SetThreadAffinityMask failed for \"%s\" (PS4 mask %#llx, error %lu)",
                 p->name, static_cast<unsigned long long>(p->attr.affinity), GetLastError());
    }
}

// ---------------------------------------------------------------------------------------------
// Thread-specific keys
// ---------------------------------------------------------------------------------------------

using KeyDestructor = PS4_ABI void (*)(void*);

struct KeyEntry {
    std::atomic<u32> allocated{0};
    std::atomic<u32> seqno{0}; // bumped at every creation, so values of an older key are ignored
    std::atomic<KeyDestructor> destructor{nullptr};
};

inline constexpr s32 kDestructorIterations = 4; // PTHREAD_DESTRUCTOR_ITERATIONS

KeyEntry g_keys[kKeysMax];
Lock g_keys_lock;

s32 KeyCreate(s32* key, KeyDestructor destructor) {
    if (key == nullptr) {
        return kEINVAL;
    }
    Guard guard(g_keys_lock);
    for (u32 i = 0; i < kKeysMax; ++i) {
        if (g_keys[i].allocated.load() == 0) {
            g_keys[i].destructor.store(destructor);
            g_keys[i].seqno.fetch_add(1);
            g_keys[i].allocated.store(1);
            *key = static_cast<s32>(i);
            LOG_DEBUG(kLog, "key %u created, destructor %p", i,
                      reinterpret_cast<void*>(destructor));
            return 0;
        }
    }
    LOG_WARN(kLog, "all %u thread-specific keys are in use", kKeysMax);
    return kEAGAIN;
}

s32 KeyDelete(s32 key) {
    if (static_cast<u32>(key) >= kKeysMax) {
        return kEINVAL;
    }
    Guard guard(g_keys_lock);
    if (g_keys[key].allocated.load() == 0) {
        return kEINVAL;
    }
    g_keys[key].allocated.store(0);
    return 0;
}

s32 SetSpecific(s32 key, void* value) {
    Pthread* self = Self();
    if (self->keys == nullptr) {
        self->keys = new (std::nothrow) KeyValue[kKeysMax]();
        if (self->keys == nullptr) {
            return kENOMEM;
        }
    }
    if (static_cast<u32>(key) >= kKeysMax || g_keys[key].allocated.load() == 0) {
        return kEINVAL;
    }
    KeyValue& slot = self->keys[key];
    if (slot.value == nullptr) {
        if (value != nullptr) {
            ++self->key_count;
        }
    } else if (value == nullptr) {
        --self->key_count;
    }
    slot.value = value;
    slot.seqno = g_keys[key].seqno.load();
    return 0;
}

void* GetSpecific(s32 key) {
    Pthread* self = t_self; // a thread without a record has no values
    if (self == nullptr || self->keys == nullptr || static_cast<u32>(key) >= kKeysMax) {
        return nullptr;
    }
    const KeyValue& slot = self->keys[key];
    if (g_keys[key].allocated.load(std::memory_order_relaxed) != 0 &&
        slot.seqno == g_keys[key].seqno.load(std::memory_order_relaxed)) {
        return slot.value;
    }
    return nullptr;
}

// What the PS4 does when a thread ends: walk the keys in ascending order, clear each non-null
// value and call the key's destructor with the old value; repeat while values remain (a destructor
// may store new ones), at most four rounds. A value whose key was deleted (or deleted and created
// again) is dropped without a call.
void RunKeyDestructors(Pthread* self) {
    if (self->keys == nullptr) {
        return;
    }
    for (s32 round = 0; round < kDestructorIterations && self->key_count > 0; ++round) {
        for (u32 key = 0; key < kKeysMax && self->key_count > 0; ++key) {
            KeyValue& slot = self->keys[key];
            if (slot.value == nullptr) {
                continue;
            }
            KeyDestructor destructor = nullptr;
            void* value = nullptr;
            {
                Guard guard(g_keys_lock);
                if (g_keys[key].allocated.load() != 0 && slot.seqno == g_keys[key].seqno.load()) {
                    destructor = g_keys[key].destructor.load();
                    value = slot.value;
                }
            }
            slot.value = nullptr;
            --self->key_count;
            if (destructor != nullptr) {
                destructor(value); // game code; no lock of ours is held
            }
        }
    }
    if (self->key_count > 0) {
        LOG_WARN(kLog, "thread \"%s\" ended with %d thread-specific values still set after %d "
                       "destructor rounds",
                 self->name, self->key_count, kDestructorIterations);
    }
    delete[] self->keys;
    self->keys = nullptr;
    self->key_count = 0;
}

// ---------------------------------------------------------------------------------------------
// Once
// ---------------------------------------------------------------------------------------------

// ScePthreadOnce as the game allocates it (PTHREAD_ONCE_INIT is all zero).
struct OnceControl {
    volatile u32 state;
    u32 padding;
    void* mutex; // unused by this implementation
};
static_assert(sizeof(OnceControl) == 16);
static_assert(offsetof(OnceControl, mutex) == 8);

inline constexpr u32 kOnceNeverDone = 0;
inline constexpr u32 kOnceDone = 1;
inline constexpr u32 kOnceInProgress = 2;
inline constexpr u32 kOnceWait = 3; // in progress and another thread sleeps until it is done

u32 OnceExchange(volatile u32* state, u32 desired, u32 expected) {
    return static_cast<u32>(_InterlockedCompareExchange(reinterpret_cast<volatile long*>(state),
                                                        static_cast<long>(desired),
                                                        static_cast<long>(expected)));
}

void OnceFinish(volatile u32* state, u32 final_state) {
    if (OnceExchange(state, final_state, kOnceInProgress) != kOnceInProgress) {
        _InterlockedExchange(reinterpret_cast<volatile long*>(state),
                             static_cast<long>(final_state));
        WakeAllU32(state);
    }
}

using OnceRoutine = PS4_ABI void (*)();

s32 Once(OnceControl* once, OnceRoutine routine) {
    if (once == nullptr || routine == nullptr) {
        return kEINVAL;
    }
    volatile u32* state = &once->state;
    for (;;) {
        const u32 seen = *state;
        if (seen == kOnceDone) {
            return 0;
        }
        if (seen == kOnceNeverDone) {
            if (OnceExchange(state, kOnceInProgress, kOnceNeverDone) == kOnceNeverDone) {
                break;
            }
        } else if (seen == kOnceInProgress) {
            if (OnceExchange(state, kOnceWait, kOnceInProgress) == kOnceInProgress) {
                WaitU32(state, kOnceWait, kNoDeadline);
            }
        } else if (seen == kOnceWait) {
            WaitU32(state, kOnceWait, kNoDeadline);
        } else {
            return kEINVAL;
        }
    }
    // If the routine ends the thread (scePthreadExit), FinishThread puts the control back to
    // "never done" so another thread can run it, as the PS4's cleanup handler does.
    Pthread* self = Self();
    OnceFrame frame{state, self->once_frames};
    self->once_frames = &frame;
    routine();
    self->once_frames = frame.previous;
    OnceFinish(state, kOnceDone);
    return 0;
}

void AbandonOnceCalls(Pthread* self) {
    for (OnceFrame* frame = self->once_frames; frame != nullptr; frame = frame->previous) {
        OnceFinish(frame->state, kOnceNeverDone);
    }
    self->once_frames = nullptr;
}

// ---------------------------------------------------------------------------------------------
// Thread attributes
// ---------------------------------------------------------------------------------------------

struct SchedParam {
    s32 sched_priority;
};
static_assert(sizeof(SchedParam) == 4);

ThreadAttr* AttrOf(ThreadAttr* const* handle) {
    return handle != nullptr ? *handle : nullptr;
}

s32 AttrInit(ThreadAttr** handle) {
    if (handle == nullptr) {
        return kEINVAL;
    }
    ThreadAttr* attr = new (std::nothrow) ThreadAttr;
    if (attr == nullptr) {
        return kENOMEM;
    }
    *handle = attr;
    return 0;
}

s32 AttrDestroy(ThreadAttr** handle) {
    if (AttrOf(handle) == nullptr) {
        return kEINVAL;
    }
    delete *handle;
    *handle = nullptr;
    return 0;
}

s32 AttrSetDetachState(ThreadAttr** handle, s32 state) {
    ThreadAttr* attr = AttrOf(handle);
    if (attr == nullptr || (state != 0 && state != 1)) { // 0 joinable, 1 detached
        return kEINVAL;
    }
    attr->flags = state != 0 ? (attr->flags | kAttrDetached) : (attr->flags & ~kAttrDetached);
    return 0;
}

s32 AttrSetStackSize(ThreadAttr** handle, u64 size) {
    ThreadAttr* attr = AttrOf(handle);
    if (attr == nullptr || size < kStackMin) {
        return kEINVAL;
    }
    attr->stack_size = size;
    return 0;
}

s32 AttrSetInheritSched(ThreadAttr** handle, s32 inherit) {
    ThreadAttr* attr = AttrOf(handle);
    if (attr == nullptr) {
        return kEINVAL;
    }
    if (inherit != kInheritSched && inherit != 0) {
        return kEOPNOTSUPP;
    }
    attr->inherit = inherit;
    return 0;
}

s32 AttrSetSchedPolicy(ThreadAttr** handle, s32 policy) {
    ThreadAttr* attr = AttrOf(handle);
    if (attr == nullptr) {
        return kEINVAL;
    }
    if (policy < kSchedFifo || policy > kSchedRoundRobin) {
        return kEOPNOTSUPP;
    }
    attr->policy = policy;
    attr->priority = policy == kSchedOther ? kPrioOtherDefault : kPrioDefault;
    return 0;
}

s32 AttrSetSchedParam(ThreadAttr** handle, const SchedParam* param) {
    ThreadAttr* attr = AttrOf(handle);
    if (attr == nullptr) {
        return kEINVAL;
    }
    if (param == nullptr) {
        return kEOPNOTSUPP;
    }
    if (attr->policy == kSchedFifo || attr->policy == kSchedRoundRobin) {
        if (param->sched_priority < kPrioHighest || param->sched_priority > kPrioLowest) {
            return kEOPNOTSUPP;
        }
    }
    attr->priority = param->sched_priority;
    return 0;
}

s32 AttrGetSchedParam(ThreadAttr* const* handle, SchedParam* param) {
    const ThreadAttr* attr = AttrOf(handle);
    if (attr == nullptr || param == nullptr) {
        return kEINVAL;
    }
    param->sched_priority = attr->priority;
    return 0;
}

s32 AttrSetAffinity(ThreadAttr** handle, u64 mask) {
    ThreadAttr* attr = AttrOf(handle);
    if (attr == nullptr) {
        return kEINVAL;
    }
    attr->affinity = mask;
    attr->affinity_set = true;
    return 0;
}

s32 AttrGetAffinity(ThreadAttr* const* handle, u64* mask) {
    const ThreadAttr* attr = AttrOf(handle);
    if (attr == nullptr || mask == nullptr) {
        return kEINVAL;
    }
    *mask = attr->affinity;
    return 0;
}

// The mask the PS4 would report for a running thread: what was set for it, else all eight cores.
u64 ThreadAffinity(const Pthread* p) {
    return p->attr.affinity_set ? p->attr.affinity : kAllCoresMask;
}

// scePthreadAttrGet: copies a running thread's attributes into an attribute object the caller
// initialised (stack bounds, detach state and the thread's current affinity included).
s32 AttrGetOfThread(Pthread* thread, ThreadAttr** handle) {
    ThreadAttr* attr = AttrOf(handle);
    if (thread == nullptr || attr == nullptr) {
        return kEINVAL;
    }
    if (!FindAndLock(thread)) {
        return kESRCH;
    }
    *attr = thread->attr;
    if (thread->detached && !thread->adopted) {
        attr->flags |= kAttrDetached;
    }
    attr->affinity = ThreadAffinity(thread);
    attr->affinity_set = true;
    if (thread->gt != nullptr) {
        const u64 size = GuestThread::StackSize(thread->gt);
        const u64 top = GuestThread::StackBase(thread->gt);
        if (size != 0 && top >= size) {
            attr->stack_size = size;
            attr->stack_addr = reinterpret_cast<void*>(top - size);
        }
    }
    thread->lock.unlock();
    return 0;
}

// ---------------------------------------------------------------------------------------------
// Thread life cycle
// ---------------------------------------------------------------------------------------------

// Host frames under a PS4 function (logging, Windows calls) are deeper than the PS4's own library
// would be, so every thread gets this much on top of what the game asked for. Stack is reserved
// address space; only the pages touched cost memory.
inline constexpr u64 kHostStackHeadroom = 0x40000;

// Everything a thread owes before it ends, in the PS4's order: thread-specific destructors run
// on the thread itself, then the record is marked finished for a joiner (or freed when detached).
void FinishThread(Pthread* self, void* result) {
    AbandonOnceCalls(self);
    RunKeyDestructors(self);
    ReleaseThreadWaitHandles();
    if (GuestThread::Thread* gt = GuestThread::Current(); gt != nullptr) {
        GuestThread::UserData(gt) = nullptr;
    }
    bool free_now;
    {
        Guard guard(self->lock);
        self->result = result;
        self->finished = true;
        self->gt = nullptr; // the host thread is about to go: nobody may use its handle any more
        free_now = self->detached;
    }
    t_self = nullptr;
    LOG_DEBUG(kLog, "thread \"%s\" (%p) finished, result %p", self->name,
              static_cast<void*>(self), result);
    if (free_now) {
        UnlinkAndFree(self);
    }
}

PS4_ABI void* ThreadStart(void* param) {
    Pthread* self = static_cast<Pthread*>(param);
    t_self = self;
    GuestThread::Thread* gt = GuestThread::Current();
    {
        // The creator holds this lock until the record is complete.
        Guard guard(self->lock);
        if (gt != nullptr) {
            self->gt = gt;
            GuestThread::UserData(gt) = self;
        }
        ApplyPriority(self);
        ApplyAffinity(self);
    }
    void* result = self->entry(self->arg);
    FinishThread(self, result);
    return result;
}

s32 CreateThread(Pthread** out, ThreadAttr* const* attr_handle, GuestThread::Entry entry,
                 void* arg, const char* name) {
    if (out == nullptr || entry == nullptr) {
        return kEINVAL;
    }
    Pthread* creator = Self();
    Pthread* p = new (std::nothrow) Pthread;
    if (p == nullptr) {
        return kEAGAIN;
    }
    if (const ThreadAttr* attr = AttrOf(attr_handle); attr != nullptr) {
        p->attr = *attr;
    }
    if (p->attr.inherit == kInheritSched) {
        p->attr.policy = creator->attr.policy;
        p->attr.priority = creator->attr.priority;
    }
    p->entry = entry;
    p->arg = arg;
    p->detached = (p->attr.flags & kAttrDetached) != 0;
    const u32 number = g_thread_counter.fetch_add(1) + 1;
    if (name != nullptr && name[0] != '\0') {
        CopyName(p->name, name);
    } else {
        std::snprintf(p->name, sizeof(p->name), "Thread%u", number);
    }
    if (p->attr.stack_addr != nullptr) {
        // Contract: game code runs on the stack Windows gave the thread.
        LOG_WARN(kLog, "thread \"%s\" asks for its own stack at %p; using a host stack of the "
                       "same size",
                 p->name, p->attr.stack_addr);
    }

    GuestThread::Params params;
    params.entry = &ThreadStart;
    params.arg = p;
    params.stack_size = (p->attr.stack_size < kStackMin ? kStackMin : p->attr.stack_size) +
                        kHostStackHeadroom;
    params.name = p->name;

    LinkThread(p);
    *out = p; // before the thread exists: it may look at its own handle

    p->lock.lock();
    GuestThread::Thread* gt = nullptr;
    std::string error;
    try {
        gt = GuestThread::Create(params, &error);
    } catch (...) {
        gt = nullptr; // no C++ exception may reach the game
    }
    if (gt == nullptr) {
        p->lock.unlock();
        LOG_ERROR(kLog, "could not start thread \"%s\": %s", p->name, error.c_str());
        *out = nullptr;
        UnlinkAndFree(p);
        return kEAGAIN;
    }
    p->gt = gt;
    if (p->detached) {
        GuestThread::Detach(gt);
    } else {
        p->gt_join = gt;
    }
    LOG_DEBUG(kLog, "created thread \"%s\" = %p, entry %p, arg %p, stack %#llx, priority %d, "
                    "affinity %#llx%s",
              p->name, static_cast<void*>(p), reinterpret_cast<void*>(entry), arg,
              static_cast<unsigned long long>(p->attr.stack_size), p->attr.priority,
              static_cast<unsigned long long>(p->attr.affinity), p->detached ? ", detached" : "");
    p->lock.unlock(); // from here on the record may disappear at any time if it is detached
    return 0;
}

s32 JoinThread(Pthread* thread, void** result_out) {
    if (thread == nullptr) {
        return kEINVAL;
    }
    Pthread* self = Self();
    if (thread == self) {
        return kEDEADLK;
    }
    if (!FindAndLock(thread)) {
        return kESRCH;
    }
    s32 error = 0;
    GuestThread::Thread* gt = nullptr;
    if (thread->detached) {
        error = kEINVAL;
    } else if (thread->joiner != nullptr) {
        error = kEOPNOTSUPP; // the PS4 allows one joiner
    } else {
        thread->joiner = self;
        gt = thread->gt_join;
    }
    thread->lock.unlock();
    if (error != 0) {
        return error;
    }
    // Only the joiner frees the record from here on, so `thread` stays valid while we wait.
    void* host_result = nullptr;
    if (gt == nullptr || !GuestThread::Join(gt, &host_result)) {
        LOG_WARN(kLog, "joining thread \"%s\" failed on the host", thread->name);
        Guard guard(thread->lock);
        thread->joiner = nullptr;
        return kEINVAL;
    }
    void* result;
    {
        Guard guard(thread->lock);
        result = thread->finished ? thread->result : host_result;
        thread->gt_join = nullptr;
    }
    UnlinkAndFree(thread);
    if (result_out != nullptr) {
        *result_out = result;
    }
    return 0;
}

s32 DetachThread(Pthread* thread) {
    if (thread == nullptr) {
        return kEINVAL;
    }
    if (!FindAndLock(thread)) {
        return kESRCH;
    }
    if (thread->detached || thread->joiner != nullptr) {
        thread->lock.unlock();
        return kEINVAL;
    }
    thread->detached = true;
    GuestThread::Thread* gt = thread->gt_join;
    thread->gt_join = nullptr;
    const bool finished = thread->finished;
    thread->lock.unlock();
    // If the thread had not finished it frees its own record when it does, possibly right now:
    // `thread` is off limits unless `finished` was already set.
    if (gt != nullptr) {
        GuestThread::Detach(gt);
    }
    if (finished) {
        UnlinkAndFree(thread);
    }
    return 0;
}

s32 SetPriority(Pthread* thread, s32 priority) {
    if (thread == nullptr) {
        return kEINVAL;
    }
    if (!FindAndLock(thread)) {
        return kESRCH;
    }
    if (priority < kPrioHighest || priority > 959) {
        LOG_WARN(kLog, "thread \"%s\": priority %d is outside the PS4's range 256..959; stored "
                       "as given",
                 thread->name, priority);
    }
    thread->attr.priority = priority;
    ApplyPriority(thread);
    thread->lock.unlock();
    return 0;
}

s32 GetPriority(Pthread* thread, s32* priority) {
    if (thread == nullptr || priority == nullptr) {
        return kEINVAL;
    }
    if (!FindAndLock(thread)) {
        return kESRCH;
    }
    *priority = thread->attr.priority;
    thread->lock.unlock();
    return 0;
}

s32 SetAffinity(Pthread* thread, u64 mask) {
    if (thread == nullptr) {
        return kEINVAL;
    }
    if ((mask & kAllCoresMask) == 0) {
        LOG_WARN(kLog, "affinity mask %#llx names none of the PS4's 8 cores",
                 static_cast<unsigned long long>(mask));
        return kEINVAL;
    }
    if (!FindAndLock(thread)) {
        return kESRCH;
    }
    thread->attr.affinity = mask;
    thread->attr.affinity_set = true;
    ApplyAffinity(thread);
    thread->lock.unlock();
    return 0;
}

s32 GetAffinity(Pthread* thread, u64* mask) {
    if (thread == nullptr || mask == nullptr) {
        return kEINVAL;
    }
    if (!FindAndLock(thread)) {
        return kESRCH;
    }
    *mask = ThreadAffinity(thread);
    thread->lock.unlock();
    return 0;
}

// ---------------------------------------------------------------------------------------------
// Mutexes
// ---------------------------------------------------------------------------------------------

inline constexpr s32 kMutexErrorCheck = 1; // the default type on the PS4
inline constexpr s32 kMutexRecursive = 2;
inline constexpr s32 kMutexNormal = 3;
inline constexpr s32 kMutexAdaptive = 4;

inline constexpr s32 kProtocolNone = 0;
inline constexpr s32 kProtocolInherit = 1;
inline constexpr s32 kProtocolProtect = 2;

inline constexpr u32 kMutexTypeMask = 0xFF;
inline constexpr s32 kAdaptiveSpins = 2000; // what the PS4's library spins before it sleeps
inline constexpr s32 kDefaultSpins = 40;

// What a ScePthreadMutexattr points at.
struct MutexAttr {
    s32 type = kMutexErrorCheck;
    s32 protocol = kProtocolNone;
    s32 ceiling = 0;
};

// What a ScePthreadMutex points at. Only `flags` has a place the PS4 dictates (see the top of
// the file); the game's libc ORs 0x100 into it and we only ever read its low byte.
struct Mutex {
    std::atomic<u32> word{0};          // 0 free, 1 held, 2 held and somebody may be asleep
    u32 magic = 0x5854554D;            // "MUTX", for whoever looks at a memory dump
    std::atomic<Pthread*> owner{nullptr};
    s32 recursion = 0;                 // extra locks by the owner (recursive type)
    s32 spins = kDefaultSpins;
    s32 protocol = kProtocolNone;
    s32 ceiling = 0;
    u32 flags = kMutexErrorCheck;      // offset 0x20: type in the low byte
    u32 reserved = 0;
    char name[32] = {};

    s32 Type() const { return static_cast<s32>(flags & kMutexTypeMask); }
};
static_assert(offsetof(Mutex, flags) == 0x20);
static_assert(sizeof(std::atomic<Pthread*>) == 8);

// Special values of the handle.
inline constexpr uintptr_t kMutexStatic = 0;         // PTHREAD_MUTEX_INITIALIZER
inline constexpr uintptr_t kMutexStaticAdaptive = 1; // PTHREAD_ADAPTIVE_MUTEX_INITIALIZER_NP
inline constexpr uintptr_t kMutexDestroyed = 2;

std::atomic<bool> g_warned_protocol{false};

Mutex* NewMutex(s32 type, s32 protocol, s32 ceiling, const char* name) {
    Mutex* m = new (std::nothrow) Mutex;
    if (m == nullptr) {
        return nullptr;
    }
    m->flags = static_cast<u32>(type);
    m->spins = type == kMutexAdaptive ? kAdaptiveSpins : kDefaultSpins;
    m->protocol = protocol;
    m->ceiling = ceiling;
    CopyName(m->name, name);
    if (protocol != kProtocolNone && !g_warned_protocol.exchange(true)) {
        LOG_WARN(kLog, "mutex \"%s\" asks for priority protocol %d; priority inheritance and "
                       "ceilings are not implemented, such mutexes behave as plain ones",
                 m->name, protocol);
    }
    return m;
}

// Reads the handle; a statically initialised mutex becomes a real one here. Several threads may
// arrive at once: each builds a mutex, one compare-and-swap wins, the others free theirs.
s32 ResolveMutex(Mutex** handle, Mutex** out) {
    if (handle == nullptr) {
        return kEINVAL;
    }
    void* volatile* slot = reinterpret_cast<void* volatile*>(handle);
    for (;;) {
        void* seen = *slot;
        const uintptr_t value = reinterpret_cast<uintptr_t>(seen);
        if (value > kMutexDestroyed) [[likely]] {
            *out = static_cast<Mutex*>(seen);
            return 0;
        }
        if (value == kMutexDestroyed) {
            return kEINVAL;
        }
        Mutex* fresh = NewMutex(value == kMutexStaticAdaptive ? kMutexAdaptive : kMutexErrorCheck,
                                kProtocolNone, 0, "static");
        if (fresh == nullptr) {
            return kENOMEM;
        }
        if (_InterlockedCompareExchangePointer(slot, fresh, seen) == seen) {
            *out = fresh;
            return 0;
        }
        delete fresh;
    }
}

void MutexAcquireSlow(Mutex* m) {
    // A short wait first: most critical sections of the game are a few instructions long.
    for (s32 i = 0; i < m->spins; ++i) {
        u32 expected = 0;
        if (m->word.load(std::memory_order_relaxed) == 0 &&
            m->word.compare_exchange_strong(expected, 1, std::memory_order_acquire)) {
            return;
        }
        _mm_pause();
    }
    // Mark "somebody sleeps" and sleep until the word could be taken in that state.
    u32 seen = m->word.exchange(2, std::memory_order_acquire);
    while (seen != 0) {
        WaitWord(m->word, 2);
        seen = m->word.exchange(2, std::memory_order_acquire);
    }
}

inline void MutexAcquire(Mutex* m, Pthread* self) {
    u32 expected = 0;
    if (!m->word.compare_exchange_strong(expected, 1, std::memory_order_acquire)) {
        MutexAcquireSlow(m);
    }
    m->owner.store(self, std::memory_order_relaxed);
}

inline void MutexRelease(Mutex* m) {
    m->owner.store(nullptr, std::memory_order_relaxed);
    if (m->word.exchange(0, std::memory_order_release) == 2) {
        WakeOne(m->word);
    }
}

// The owner locks again.
s32 MutexRelock(Mutex* m, bool try_only) {
    switch (m->Type()) {
    case kMutexRecursive:
        if (m->recursion + 1 <= 0) {
            return kEAGAIN;
        }
        ++m->recursion;
        return 0;
    case kMutexErrorCheck:
    case kMutexAdaptive:
        return try_only ? kEBUSY : kEDEADLK;
    case kMutexNormal:
        if (try_only) {
            return kEBUSY;
        }
        // The PS4 hangs the thread here on purpose; so do we, after saying so.
        LOG_ERROR(kLog, "thread \"%s\" locks normal mutex \"%s\" (%p) that it already holds: "
                        "deadlock, as on the PS4",
                  Self()->name, m->name, static_cast<void*>(m));
        for (;;) {
            std::atomic<u32> never{0};
            WaitWord(never, 0);
        }
    default:
        LOG_WARN(kLog, "mutex %p has unknown type %d", static_cast<void*>(m), m->Type());
        return kEINVAL;
    }
}

s32 MutexInit(Mutex** handle, MutexAttr* const* attr_handle, const char* name) {
    if (handle == nullptr) {
        return kEINVAL;
    }
    MutexAttr attr;
    if (attr_handle != nullptr && *attr_handle != nullptr) {
        attr = **attr_handle;
        if (attr.type < kMutexErrorCheck || attr.type > kMutexAdaptive ||
            attr.protocol < kProtocolNone || attr.protocol > kProtocolProtect) {
            return kEINVAL;
        }
    }
    Mutex* m = NewMutex(attr.type, attr.protocol, attr.ceiling, name);
    if (m == nullptr) {
        return kENOMEM;
    }
    *handle = m;
    LOG_TRACE(kLog, "mutex \"%s\" = %p, type %d", m->name, static_cast<void*>(m), attr.type);
    return 0;
}

s32 MutexDestroy(Mutex** handle) {
    if (handle == nullptr) {
        return kEINVAL;
    }
    Mutex* m = *handle;
    const uintptr_t value = reinterpret_cast<uintptr_t>(m);
    if (value < kMutexDestroyed) {
        return 0; // statically initialised and never used: nothing to free
    }
    if (value == kMutexDestroyed) {
        return kEINVAL;
    }
    if (m->owner.load() != nullptr) {
        return kEBUSY;
    }
    *handle = reinterpret_cast<Mutex*>(kMutexDestroyed);
    m->magic = 0;
    delete m;
    return 0;
}

s32 MutexLock(Mutex** handle) {
    Mutex* m;
    if (const s32 error = ResolveMutex(handle, &m); error != 0) {
        return error;
    }
    Pthread* self = Self();
    if (m->owner.load(std::memory_order_relaxed) == self) {
        return MutexRelock(m, false);
    }
    MutexAcquire(m, self);
    return 0;
}

s32 MutexTryLock(Mutex** handle) {
    Mutex* m;
    if (const s32 error = ResolveMutex(handle, &m); error != 0) {
        return error;
    }
    Pthread* self = Self();
    if (m->owner.load(std::memory_order_relaxed) == self) {
        return MutexRelock(m, true);
    }
    u32 expected = 0;
    if (!m->word.compare_exchange_strong(expected, 1, std::memory_order_acquire)) {
        return kEBUSY;
    }
    m->owner.store(self, std::memory_order_relaxed);
    return 0;
}

s32 MutexUnlock(Mutex** handle) {
    if (handle == nullptr) {
        return kEINVAL;
    }
    Mutex* m = *handle;
    const uintptr_t value = reinterpret_cast<uintptr_t>(m);
    if (value <= kMutexDestroyed) [[unlikely]] {
        // A statically initialised mutex nobody locked yet has no owner.
        return value == kMutexDestroyed ? kEINVAL : kEPERM;
    }
    if (m->owner.load(std::memory_order_relaxed) != Self()) [[unlikely]] {
        return kEPERM;
    }
    if (m->recursion > 0 && m->Type() == kMutexRecursive) {
        --m->recursion;
        return 0;
    }
    MutexRelease(m);
    return 0;
}

s32 MutexAttrInit(MutexAttr** handle) {
    if (handle == nullptr) {
        return kEINVAL;
    }
    MutexAttr* attr = new (std::nothrow) MutexAttr;
    if (attr == nullptr) {
        return kENOMEM;
    }
    *handle = attr;
    return 0;
}

s32 MutexAttrDestroy(MutexAttr** handle) {
    if (handle == nullptr || *handle == nullptr) {
        return kEINVAL;
    }
    delete *handle;
    *handle = nullptr;
    return 0;
}

s32 MutexAttrSetType(MutexAttr** handle, s32 type) {
    if (handle == nullptr || *handle == nullptr || type < kMutexErrorCheck ||
        type > kMutexAdaptive) {
        return kEINVAL;
    }
    (*handle)->type = type;
    return 0;
}

s32 MutexAttrSetProtocol(MutexAttr** handle, s32 protocol) {
    if (handle == nullptr || *handle == nullptr || protocol < kProtocolNone ||
        protocol > kProtocolProtect) {
        return kEINVAL;
    }
    (*handle)->protocol = protocol;
    (*handle)->ceiling = kPrioLowest;
    return 0;
}

// ---------------------------------------------------------------------------------------------
// Condition variables
// ---------------------------------------------------------------------------------------------

// What a ScePthreadCond points at. A waiter remembers `sequence`, releases the mutex and sleeps
// while the number is unchanged; signal and broadcast change it and wake one or all sleepers.
// A waiter may therefore return without having been the one "chosen" by a signal (a spurious
// wake-up, which the interface allows); a signal is never lost.
struct Cond {
    WaitSignal sequence;
    u32 waiters = 0;
    bool doomed = false;
};

// Protects the handle and its waiter count from destroy until each caller has finished with it.
// Never held while waiting on the condition or taking the caller's mutex.
Lock g_cond_lock;
inline constexpr uintptr_t kCondStatic = 0;
inline constexpr uintptr_t kCondDestroyed = 1;

// Called with g_cond_lock held.
s32 ResolveCond(Cond** handle, Cond** out) {
    if (handle == nullptr) {
        return kEINVAL;
    }
    const uintptr_t value = reinterpret_cast<uintptr_t>(*handle);
    if (value == kCondDestroyed) {
        return kEINVAL;
    }
    if (value == kCondStatic) {
        *handle = new (std::nothrow) Cond;
        if (*handle == nullptr) {
            return kENOMEM;
        }
    }
    *out = *handle;
    return 0;
}

s32 CondInit(Cond** handle) {
    if (handle == nullptr) {
        return kEINVAL;
    }
    Cond* cv = new (std::nothrow) Cond;
    if (cv == nullptr) {
        return kENOMEM;
    }
    Guard guard(g_cond_lock);
    *handle = cv;
    return 0;
}

s32 CondDestroy(Cond** handle, void* caller) {
    if (handle == nullptr) {
        return kEINVAL;
    }
    u32 waiters;
    {
        Guard guard(g_cond_lock);
        Cond* cv = *handle;
        const uintptr_t value = reinterpret_cast<uintptr_t>(cv);
        if (value == kCondStatic) {
            return 0;
        }
        if (value == kCondDestroyed) {
            return kEINVAL;
        }
        *handle = reinterpret_cast<Cond*>(kCondDestroyed);
        waiters = cv->waiters;
        if (waiters == 0) {
            delete cv;
            return 0;
        }
        cv->doomed = true;
    }
    LOG_WARN(kLog, "scePthreadCondDestroy(%p): %u active waiter(s), guest caller %p",
             static_cast<void*>(handle), waiters, caller);
    return 0;
}

// The caller must hold the mutex; it is released for the wait (all recursion levels) and held
// again, with the same depth, when this returns, also on a timeout.
s32 CondWait(Cond** handle, Mutex** mutex_handle, u64 deadline) {
    Cond* cv;
    Mutex* m;
    Pthread* self;
    u32 sequence;
    {
        Guard guard(g_cond_lock);
        if (const s32 error = ResolveCond(handle, &cv); error != 0) {
            return error;
        }
        if (mutex_handle == nullptr) {
            return kEINVAL;
        }
        m = *mutex_handle;
        const uintptr_t value = reinterpret_cast<uintptr_t>(m);
        if (value <= kMutexDestroyed) {
            return value == kMutexDestroyed ? kEINVAL : kEPERM;
        }
        self = Self();
        if (m->owner.load(std::memory_order_relaxed) != self) {
            return kEPERM;
        }
        ++cv->waiters;
        sequence = cv->sequence.Load();
    }
    const s32 recursion = m->recursion;
    m->recursion = 0;
    MutexRelease(m);

    s32 result = 0;
    for (;;) {
        const bool in_time = cv->sequence.Wait(sequence, deadline);
        if (cv->sequence.Load() != sequence) {
            break; // signalled (a signal that raced with the timeout counts as a signal)
        }
        if (!in_time) {
            result = kETIMEDOUT;
            break;
        }
    }
    {
        Guard guard(g_cond_lock);
        if (--cv->waiters == 0 && cv->doomed) {
            delete cv;
        }
    }

    MutexAcquire(m, self);
    m->recursion = recursion;
    return result;
}

s32 CondSignal(Cond** handle, bool everyone) {
    Guard guard(g_cond_lock);
    Cond* cv;
    if (const s32 error = ResolveCond(handle, &cv); error != 0) {
        return error;
    }
    if (cv->waiters != 0) {
        cv->sequence.IncrementAndWake(everyone);
    }
    return 0;
}

// ---------------------------------------------------------------------------------------------
// Read-write locks
// ---------------------------------------------------------------------------------------------

// What a ScePthreadRwlock points at. Writers go first: a reader waits while a writer holds the
// lock or waits for it, unless that reader already holds some read lock (it may be taking this
// one recursively, and making it wait behind the writer would deadlock both).
struct Rwlock {
    Lock guard;
    std::atomic<u32> sequence{0}; // bumped whenever the lock becomes available
    u32 sleepers = 0;
    s32 readers = 0;
    s32 waiting_writers = 0;
    Pthread* writer = nullptr;
    char name[32] = {};
};

inline constexpr uintptr_t kRwlockStatic = 0;
inline constexpr uintptr_t kRwlockDestroyed = 1;

Rwlock* NewRwlock(const char* name) {
    Rwlock* rw = new (std::nothrow) Rwlock;
    if (rw != nullptr) {
        CopyName(rw->name, name);
    }
    return rw;
}

s32 ResolveRwlock(Rwlock** handle, Rwlock** out) {
    if (handle == nullptr) {
        return kEINVAL;
    }
    void* volatile* slot = reinterpret_cast<void* volatile*>(handle);
    for (;;) {
        void* seen = *slot;
        const uintptr_t value = reinterpret_cast<uintptr_t>(seen);
        if (value > kRwlockDestroyed) [[likely]] {
            *out = static_cast<Rwlock*>(seen);
            return 0;
        }
        if (value == kRwlockDestroyed) {
            return kEINVAL;
        }
        Rwlock* fresh = NewRwlock("static");
        if (fresh == nullptr) {
            return kENOMEM;
        }
        if (_InterlockedCompareExchangePointer(slot, fresh, seen) == seen) {
            *out = fresh;
            return 0;
        }
        delete fresh;
    }
}

s32 RwlockInit(Rwlock** handle, const char* name) {
    if (handle == nullptr) {
        return kEINVAL;
    }
    Rwlock* rw = NewRwlock(name);
    if (rw == nullptr) {
        return kENOMEM;
    }
    *handle = rw;
    return 0;
}

s32 RwlockDestroy(Rwlock** handle) {
    if (handle == nullptr) {
        return kEINVAL;
    }
    Rwlock* rw = *handle;
    const uintptr_t value = reinterpret_cast<uintptr_t>(rw);
    if (value == kRwlockStatic) {
        return 0;
    }
    if (value == kRwlockDestroyed) {
        return kEINVAL;
    }
    *handle = reinterpret_cast<Rwlock*>(kRwlockDestroyed);
    delete rw;
    return 0;
}

// Sleeps until the lock's state changed; rw->guard is held on entry and on return.
void RwlockSleep(Rwlock* rw) {
    const u32 sequence = rw->sequence.load();
    ++rw->sleepers;
    rw->guard.unlock();
    WaitWord(rw->sequence, sequence);
    rw->guard.lock();
    --rw->sleepers;
}

// Call with rw->guard held, after the lock became available; returns with it released.
void RwlockWakeAndUnlock(Rwlock* rw) {
    const bool wake = rw->sleepers != 0;
    if (wake) {
        rw->sequence.fetch_add(1);
    }
    rw->guard.unlock();
    if (wake) {
        WakeAll(rw->sequence);
    }
}

s32 RwlockRead(Rwlock** handle, bool try_only) {
    Rwlock* rw;
    if (const s32 error = ResolveRwlock(handle, &rw); error != 0) {
        return error;
    }
    Pthread* self = Self();
    rw->guard.lock();
    if (rw->writer == self) {
        rw->guard.unlock();
        if (try_only) {
            return kEBUSY;
        }
        // The PS4 would sleep for ever here; reporting the deadlock is the kinder answer.
        LOG_WARN(kLog, "thread \"%s\" asks for a read lock on rwlock \"%s\" it holds for writing",
                 self->name, rw->name);
        return kEDEADLK;
    }
    while (rw->writer != nullptr || (rw->waiting_writers > 0 && self->rdlock_count == 0)) {
        if (try_only) {
            rw->guard.unlock();
            return kEBUSY;
        }
        RwlockSleep(rw);
    }
    ++rw->readers;
    ++self->rdlock_count;
    rw->guard.unlock();
    return 0;
}

s32 RwlockWrite(Rwlock** handle, bool try_only) {
    Rwlock* rw;
    if (const s32 error = ResolveRwlock(handle, &rw); error != 0) {
        return error;
    }
    Pthread* self = Self();
    rw->guard.lock();
    if (rw->writer == self) {
        rw->guard.unlock();
        if (try_only) {
            return kEBUSY;
        }
        LOG_WARN(kLog, "thread \"%s\" asks again for the write lock of rwlock \"%s\" it holds",
                 self->name, rw->name);
        return kEDEADLK;
    }
    if (rw->writer != nullptr || rw->readers > 0) {
        if (try_only) {
            rw->guard.unlock();
            return kEBUSY;
        }
        ++rw->waiting_writers;
        while (rw->writer != nullptr || rw->readers > 0) {
            RwlockSleep(rw);
        }
        --rw->waiting_writers;
    }
    rw->writer = self;
    rw->guard.unlock();
    return 0;
}

s32 RwlockUnlock(Rwlock** handle) {
    if (handle == nullptr) {
        return kEINVAL;
    }
    Rwlock* rw = *handle;
    if (reinterpret_cast<uintptr_t>(rw) <= kRwlockDestroyed) {
        return kEINVAL;
    }
    Pthread* self = Self();
    rw->guard.lock();
    if (rw->writer == self) {
        rw->writer = nullptr;
        RwlockWakeAndUnlock(rw);
        return 0;
    }
    if (rw->writer != nullptr || rw->readers == 0) {
        rw->guard.unlock();
        return kEPERM; // held for writing by another thread, or not held at all
    }
    --rw->readers;
    if (self->rdlock_count > 0) {
        --self->rdlock_count;
    }
    if (rw->readers == 0) {
        RwlockWakeAndUnlock(rw);
    } else {
        rw->guard.unlock();
    }
    return 0;
}

// ---------------------------------------------------------------------------------------------
// Functions the game calls: "scePthread" names (libkernel), errors in the 0x8002xxxx form
// ---------------------------------------------------------------------------------------------

// Creates a thread running entry(arg). attr may be null (defaults: joinable, 1 MiB stack,
// scheduling inherited from the creator). The name shows up in logs and crash reports.
PS4_ABI s32 scePthreadCreate(Pthread** thread, ThreadAttr* const* attr, GuestThread::Entry entry,
                             void* arg, const char* name) {
    return Sce(CreateThread(thread, attr, entry, arg, name));
}

// Waits for the thread to end and hands out what its function returned (or gave scePthreadExit).
PS4_ABI s32 scePthreadJoin(Pthread* thread, void** result) {
    return Sce(JoinThread(thread, result));
}

PS4_ABI s32 scePthreadDetach(Pthread* thread) {
    return Sce(DetachThread(thread));
}

// Ends the calling thread: thread-specific destructors run, then a joiner receives `value`.
// Cleanup handlers (pthread_cleanup_push) do not exist here: the game cannot register any.
[[noreturn]] PS4_ABI void scePthreadExit(void* value) {
    Pthread* self = Self();
    LOG_DEBUG(kLog, "scePthreadExit(%p) on \"%s\"", value, self->name);
    FinishThread(self, value);
    GuestThread::Exit(value);
}

PS4_ABI Pthread* scePthreadSelf() {
    return Self();
}

PS4_ABI s32 scePthreadEqual(Pthread* a, Pthread* b) {
    return a == b ? 1 : 0;
}

PS4_ABI s32 scePthreadYield() {
    SwitchToThread();
    return 0;
}

// Runs routine() exactly once per control block, however many threads call at the same time;
// the others wait until it has returned.
PS4_ABI s32 scePthreadOnce(OnceControl* once, OnceRoutine routine) {
    return Sce(Once(once, routine));
}

// Priorities are stored as given (256 most urgent .. 767, default 700) and mapped onto five
// Windows levels. No range error: the game traps on any failure of these two.
PS4_ABI s32 scePthreadGetprio(Pthread* thread, s32* priority) {
    return Sce(GetPriority(thread, priority));
}

PS4_ABI s32 scePthreadSetprio(Pthread* thread, s32 priority) {
    return Sce(SetPriority(thread, priority));
}

// Affinity masks name PS4 cores (bits 0..7). A thread whose mask was never set reports 0xFF.
PS4_ABI s32 scePthreadGetaffinity(Pthread* thread, u64* mask) {
    return Sce(GetAffinity(thread, mask));
}

PS4_ABI s32 scePthreadSetaffinity(Pthread* thread, u64 mask) {
    return Sce(SetAffinity(thread, mask));
}

PS4_ABI s32 scePthreadAttrInit(ThreadAttr** attr) {
    return Sce(AttrInit(attr));
}

PS4_ABI s32 scePthreadAttrDestroy(ThreadAttr** attr) {
    return Sce(AttrDestroy(attr));
}

PS4_ABI s32 scePthreadAttrGet(Pthread* thread, ThreadAttr** attr) {
    return Sce(AttrGetOfThread(thread, attr));
}

PS4_ABI s32 scePthreadAttrGetaffinity(ThreadAttr* const* attr, u64* mask) {
    return Sce(AttrGetAffinity(attr, mask));
}

PS4_ABI s32 scePthreadAttrSetaffinity(ThreadAttr** attr, u64 mask) {
    return Sce(AttrSetAffinity(attr, mask));
}

PS4_ABI s32 scePthreadAttrGetschedparam(ThreadAttr* const* attr, SchedParam* param) {
    return Sce(AttrGetSchedParam(attr, param));
}

PS4_ABI s32 scePthreadAttrSetschedparam(ThreadAttr** attr, const SchedParam* param) {
    return Sce(AttrSetSchedParam(attr, param));
}

// The policy is recorded and decides the default priority; the host scheduler is not told.
PS4_ABI s32 scePthreadAttrSetschedpolicy(ThreadAttr** attr, s32 policy) {
    return Sce(AttrSetSchedPolicy(attr, policy));
}

PS4_ABI s32 scePthreadAttrSetinheritsched(ThreadAttr** attr, s32 inherit) {
    return Sce(AttrSetInheritSched(attr, inherit));
}

PS4_ABI s32 scePthreadAttrSetdetachstate(ThreadAttr** attr, s32 state) {
    return Sce(AttrSetDetachState(attr, state));
}

PS4_ABI s32 scePthreadAttrSetstacksize(ThreadAttr** attr, u64 size) {
    return Sce(AttrSetStackSize(attr, size));
}

PS4_ABI s32 scePthreadMutexInit(Mutex** mutex, MutexAttr* const* attr, const char* name) {
    return Sce(MutexInit(mutex, attr, name));
}

PS4_ABI s32 scePthreadMutexDestroy(Mutex** mutex) {
    return Sce(MutexDestroy(mutex));
}

PS4_ABI s32 scePthreadMutexLock(Mutex** mutex) {
    return Sce(MutexLock(mutex));
}

PS4_ABI s32 scePthreadMutexTrylock(Mutex** mutex) {
    return Sce(MutexTryLock(mutex));
}

PS4_ABI s32 scePthreadMutexUnlock(Mutex** mutex) {
    return Sce(MutexUnlock(mutex));
}

PS4_ABI s32 scePthreadMutexattrInit(MutexAttr** attr) {
    return Sce(MutexAttrInit(attr));
}

PS4_ABI s32 scePthreadMutexattrDestroy(MutexAttr** attr) {
    return Sce(MutexAttrDestroy(attr));
}

PS4_ABI s32 scePthreadMutexattrSettype(MutexAttr** attr, s32 type) {
    return Sce(MutexAttrSetType(attr, type));
}

// Recorded only: see NewMutex.
PS4_ABI s32 scePthreadMutexattrSetprotocol(MutexAttr** attr, s32 protocol) {
    return Sce(MutexAttrSetProtocol(attr, protocol));
}

// The attribute argument (clock, process sharing) is ignored: the game has no function to build
// one, it passes null.
PS4_ABI s32 scePthreadCondInit(Cond** cond, const void* attr, const char* name) {
    if (attr != nullptr) {
        LOG_WARN(kLog, "scePthreadCondInit(\"%s\"): condition attributes are ignored",
                 name != nullptr ? name : "");
    }
    return Sce(CondInit(cond));
}

// Invalidate the handle without waking waiters, as in FreeBSD 9. Keep the record until the
// last waiter finishes using it. Waits without a timeout may remain blocked indefinitely.
PS4_ABI s32 scePthreadCondDestroy(Cond** cond) {
    return Sce(CondDestroy(cond, __builtin_return_address(0)));
}

PS4_ABI s32 scePthreadCondWait(Cond** cond, Mutex** mutex) {
    return Sce(CondWait(cond, mutex, kNoDeadline));
}

// The timeout is relative, in microseconds (unlike pthread_cond_timedwait's absolute time).
PS4_ABI s32 scePthreadCondTimedwait(Cond** cond, Mutex** mutex, u32 microseconds) {
    return Sce(CondWait(cond, mutex, DeadlineAfterUs(microseconds)));
}

PS4_ABI s32 scePthreadCondSignal(Cond** cond) {
    return Sce(CondSignal(cond, false));
}

PS4_ABI s32 scePthreadCondBroadcast(Cond** cond) {
    return Sce(CondSignal(cond, true));
}

// The attribute argument is ignored (the game cannot build one).
PS4_ABI s32 scePthreadRwlockInit(Rwlock** rwlock, const void* attr, const char* name) {
    if (attr != nullptr) {
        LOG_WARN(kLog, "scePthreadRwlockInit: rwlock attributes are ignored");
    }
    return Sce(RwlockInit(rwlock, name));
}

PS4_ABI s32 scePthreadRwlockDestroy(Rwlock** rwlock) {
    return Sce(RwlockDestroy(rwlock));
}

PS4_ABI s32 scePthreadRwlockRdlock(Rwlock** rwlock) {
    return Sce(RwlockRead(rwlock, false));
}

PS4_ABI s32 scePthreadRwlockTryrdlock(Rwlock** rwlock) {
    return Sce(RwlockRead(rwlock, true));
}

PS4_ABI s32 scePthreadRwlockWrlock(Rwlock** rwlock) {
    return Sce(RwlockWrite(rwlock, false));
}

PS4_ABI s32 scePthreadRwlockTrywrlock(Rwlock** rwlock) {
    return Sce(RwlockWrite(rwlock, true));
}

PS4_ABI s32 scePthreadRwlockUnlock(Rwlock** rwlock) {
    return Sce(RwlockUnlock(rwlock));
}

PS4_ABI s32 scePthreadKeyCreate(s32* key, KeyDestructor destructor) {
    return Sce(KeyCreate(key, destructor));
}

PS4_ABI s32 scePthreadKeyDelete(s32 key) {
    return Sce(KeyDelete(key));
}

PS4_ABI void* scePthreadGetspecific(s32 key) {
    return GetSpecific(key);
}

PS4_ABI s32 scePthreadSetspecific(s32 key, void* value) {
    return Sce(SetSpecific(key, value));
}

// ---------------------------------------------------------------------------------------------
// Functions the game calls: POSIX names (libkernel and libScePosix), plain errno as the result
// ---------------------------------------------------------------------------------------------

namespace Posix {

PS4_ABI s32 pthread_attr_init(ThreadAttr** attr) {
    return AttrInit(attr);
}

PS4_ABI s32 pthread_attr_setdetachstate(ThreadAttr** attr, s32 state) {
    return AttrSetDetachState(attr, state);
}

PS4_ABI s32 pthread_create_name_np(Pthread** thread, ThreadAttr* const* attr,
                                   GuestThread::Entry entry, void* arg, const char* name) {
    return CreateThread(thread, attr, entry, arg, name);
}

PS4_ABI s32 pthread_join(Pthread* thread, void** result) {
    return JoinThread(thread, result);
}

PS4_ABI Pthread* pthread_self() {
    return Self();
}

PS4_ABI s32 pthread_mutex_init(Mutex** mutex, MutexAttr* const* attr) {
    return MutexInit(mutex, attr, nullptr);
}

PS4_ABI s32 pthread_mutex_destroy(Mutex** mutex) {
    return MutexDestroy(mutex);
}

PS4_ABI s32 pthread_mutex_lock(Mutex** mutex) {
    return MutexLock(mutex);
}

PS4_ABI s32 pthread_mutex_trylock(Mutex** mutex) {
    return MutexTryLock(mutex);
}

PS4_ABI s32 pthread_mutex_unlock(Mutex** mutex) {
    return MutexUnlock(mutex);
}

PS4_ABI s32 pthread_mutexattr_init(MutexAttr** attr) {
    return MutexAttrInit(attr);
}

PS4_ABI s32 pthread_mutexattr_destroy(MutexAttr** attr) {
    return MutexAttrDestroy(attr);
}

PS4_ABI s32 pthread_mutexattr_settype(MutexAttr** attr, s32 type) {
    return MutexAttrSetType(attr, type);
}

// __error: the address of the calling thread's errno.
PS4_ABI s32* ErrnoLocation() {
    return GuestThread::Errno();
}

// __pthread_cxa_finalize(dl_phdr_info*): the PS4's libc calls it when a module is unloaded so
// the thread library can forget fork handlers that live in that module. There is no fork here,
// so there is nothing to forget. Fixed behaviour: does nothing.
PS4_ABI void PthreadCxaFinalize(void* module_info) {
    LOG_DEBUG(kLog, "__pthread_cxa_finalize(%p): nothing to do", module_info);
}

} // namespace Posix

HLE_FUNCTION("libkernel", "scePthreadCreate", scePthreadCreate);
HLE_FUNCTION("libkernel", "scePthreadJoin", scePthreadJoin);
HLE_FUNCTION("libkernel", "scePthreadDetach", scePthreadDetach);
HLE_FUNCTION("libkernel", "scePthreadExit", scePthreadExit);
HLE_FUNCTION("libkernel", "scePthreadSelf", scePthreadSelf);
HLE_FUNCTION("libkernel", "scePthreadEqual", scePthreadEqual);
HLE_FUNCTION("libkernel", "scePthreadYield", scePthreadYield);
HLE_FUNCTION("libkernel", "scePthreadOnce", scePthreadOnce);
HLE_FUNCTION("libkernel", "scePthreadGetprio", scePthreadGetprio);
HLE_FUNCTION("libkernel", "scePthreadSetprio", scePthreadSetprio);
HLE_FUNCTION("libkernel", "scePthreadGetaffinity", scePthreadGetaffinity);
HLE_FUNCTION("libkernel", "scePthreadSetaffinity", scePthreadSetaffinity);
HLE_FUNCTION("libkernel", "scePthreadAttrInit", scePthreadAttrInit);
HLE_FUNCTION("libkernel", "scePthreadAttrDestroy", scePthreadAttrDestroy);
HLE_FUNCTION("libkernel", "scePthreadAttrGet", scePthreadAttrGet);
HLE_FUNCTION("libkernel", "scePthreadAttrGetaffinity", scePthreadAttrGetaffinity);
HLE_FUNCTION("libkernel", "scePthreadAttrSetaffinity", scePthreadAttrSetaffinity);
HLE_FUNCTION("libkernel", "scePthreadAttrGetschedparam", scePthreadAttrGetschedparam);
HLE_FUNCTION("libkernel", "scePthreadAttrSetschedparam", scePthreadAttrSetschedparam);
HLE_FUNCTION("libkernel", "scePthreadAttrSetschedpolicy", scePthreadAttrSetschedpolicy);
HLE_FUNCTION("libkernel", "scePthreadAttrSetinheritsched", scePthreadAttrSetinheritsched);
HLE_FUNCTION("libkernel", "scePthreadAttrSetdetachstate", scePthreadAttrSetdetachstate);
HLE_FUNCTION("libkernel", "scePthreadAttrSetstacksize", scePthreadAttrSetstacksize);
HLE_FUNCTION("libkernel", "scePthreadMutexInit", scePthreadMutexInit);
HLE_FUNCTION("libkernel", "scePthreadMutexDestroy", scePthreadMutexDestroy);
HLE_FUNCTION("libkernel", "scePthreadMutexLock", scePthreadMutexLock);
HLE_FUNCTION("libkernel", "scePthreadMutexTrylock", scePthreadMutexTrylock);
HLE_FUNCTION("libkernel", "scePthreadMutexUnlock", scePthreadMutexUnlock);
HLE_FUNCTION("libkernel", "scePthreadMutexattrInit", scePthreadMutexattrInit);
HLE_FUNCTION("libkernel", "scePthreadMutexattrDestroy", scePthreadMutexattrDestroy);
HLE_FUNCTION("libkernel", "scePthreadMutexattrSettype", scePthreadMutexattrSettype);
HLE_FUNCTION("libkernel", "scePthreadMutexattrSetprotocol", scePthreadMutexattrSetprotocol);
HLE_FUNCTION("libkernel", "scePthreadCondInit", scePthreadCondInit);
HLE_FUNCTION("libkernel", "scePthreadCondDestroy", scePthreadCondDestroy);
HLE_FUNCTION("libkernel", "scePthreadCondWait", scePthreadCondWait);
HLE_FUNCTION("libkernel", "scePthreadCondTimedwait", scePthreadCondTimedwait);
HLE_FUNCTION("libkernel", "scePthreadCondSignal", scePthreadCondSignal);
HLE_FUNCTION("libkernel", "scePthreadCondBroadcast", scePthreadCondBroadcast);
HLE_FUNCTION("libkernel", "scePthreadRwlockInit", scePthreadRwlockInit);
HLE_FUNCTION("libkernel", "scePthreadRwlockDestroy", scePthreadRwlockDestroy);
HLE_FUNCTION("libkernel", "scePthreadRwlockRdlock", scePthreadRwlockRdlock);
HLE_FUNCTION("libkernel", "scePthreadRwlockTryrdlock", scePthreadRwlockTryrdlock);
HLE_FUNCTION("libkernel", "scePthreadRwlockWrlock", scePthreadRwlockWrlock);
HLE_FUNCTION("libkernel", "scePthreadRwlockTrywrlock", scePthreadRwlockTrywrlock);
HLE_FUNCTION("libkernel", "scePthreadRwlockUnlock", scePthreadRwlockUnlock);
HLE_FUNCTION("libkernel", "scePthreadKeyCreate", scePthreadKeyCreate);
HLE_FUNCTION("libkernel", "scePthreadKeyDelete", scePthreadKeyDelete);
HLE_FUNCTION("libkernel", "scePthreadGetspecific", scePthreadGetspecific);
HLE_FUNCTION("libkernel", "scePthreadSetspecific", scePthreadSetspecific);
HLE_FUNCTION("libkernel", "pthread_mutex_lock", Posix::pthread_mutex_lock);
HLE_FUNCTION("libkernel", "pthread_mutex_unlock", Posix::pthread_mutex_unlock);
HLE_FUNCTION("libkernel", "__error", Posix::ErrnoLocation);
HLE_FUNCTION("libkernel", "__pthread_cxa_finalize", Posix::PthreadCxaFinalize);

HLE_FUNCTION("libScePosix", "pthread_attr_init", Posix::pthread_attr_init);
HLE_FUNCTION("libScePosix", "pthread_attr_setdetachstate", Posix::pthread_attr_setdetachstate);
HLE_FUNCTION("libScePosix", "pthread_create_name_np", Posix::pthread_create_name_np);
HLE_FUNCTION("libScePosix", "pthread_join", Posix::pthread_join);
HLE_FUNCTION("libScePosix", "pthread_self", Posix::pthread_self);
HLE_FUNCTION("libScePosix", "pthread_mutex_init", Posix::pthread_mutex_init);
HLE_FUNCTION("libScePosix", "pthread_mutex_destroy", Posix::pthread_mutex_destroy);
HLE_FUNCTION("libScePosix", "pthread_mutex_lock", Posix::pthread_mutex_lock);
HLE_FUNCTION("libScePosix", "pthread_mutex_trylock", Posix::pthread_mutex_trylock);
HLE_FUNCTION("libScePosix", "pthread_mutex_unlock", Posix::pthread_mutex_unlock);
HLE_FUNCTION("libScePosix", "pthread_mutexattr_init", Posix::pthread_mutexattr_init);
HLE_FUNCTION("libScePosix", "pthread_mutexattr_destroy", Posix::pthread_mutexattr_destroy);
HLE_FUNCTION("libScePosix", "pthread_mutexattr_settype", Posix::pthread_mutexattr_settype);

} // namespace
} // namespace Kernel::Sync
