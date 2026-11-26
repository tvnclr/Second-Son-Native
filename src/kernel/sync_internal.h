// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <atomic>

#include "base/types.h"
#include "core/guest_thread.h"
#include "kernel/errors.h"

// Shared between src/kernel/pthread.cpp (threads, mutexes, condition variables, read-write locks,
// keys) and src/kernel/sync.cpp (sleeping, semaphores, event flags, event queues). Nothing here is
// for other packages: they use the PS4 functions themselves or kernel/equeue.h.
//
// Locks and other address waits use WaitOnAddress. WaitSignal also supports high-resolution
// deadlines using handles shared by the waits on each thread.
namespace Kernel::Sync {

// ---------------------------------------------------------------------------------------------
// Time and blocking
// ---------------------------------------------------------------------------------------------

// Nanoseconds from a clock that never goes backwards (QueryPerformanceCounter).
u64 MonotonicNs();

// A deadline is a MonotonicNs() value; kNoDeadline waits for ever.
inline constexpr u64 kNoDeadline = ~0ull;
u64 DeadlineAfterNs(u64 nanoseconds); // saturates instead of wrapping
inline u64 DeadlineAfterUs(u64 microseconds) {
    return microseconds > kNoDeadline / 1000 ? kNoDeadline : DeadlineAfterNs(microseconds * 1000);
}
// Microseconds left until `deadline`, 0 when it has passed.
u64 RemainingUs(u64 deadline);

// Sleeps while *addr == expected. Returns false only when the deadline passed with the word
// unchanged; true means "look again" (it changed, somebody woke us, or the system woke us for no
// reason). Finite deadlines here are the fallback for hosts without the precise wait handles.
bool WaitU32(const volatile u32* addr, u32 expected, u64 deadline);
void WakeOneU32(const volatile u32* addr);
void WakeAllU32(const volatile u32* addr);

static_assert(sizeof(std::atomic<u32>) == sizeof(u32));
inline bool WaitWord(std::atomic<u32>& word, u32 expected, u64 deadline = kNoDeadline) {
    return WaitU32(reinterpret_cast<const volatile u32*>(&word), expected, deadline);
}
inline void WakeOne(std::atomic<u32>& word) {
    WakeOneU32(reinterpret_cast<const volatile u32*>(&word));
}
inline void WakeAll(std::atomic<u32>& word) {
    WakeAllU32(reinterpret_cast<const volatile u32*>(&word));
}

// Puts the calling thread to sleep for this long, with sub-millisecond accuracy where Windows
// offers it (high-resolution waitable timer, one per thread, created on first use).
void SleepNs(u64 nanoseconds);
// Frees the timer and wake event kept for the calling thread before a guest thread exits.
void ReleaseThreadWaitHandles();

// A small lock for our own bookkeeping: 4 bytes, no owner, not recursive. States: 0 free, 1 held,
// 2 held and somebody may be asleep waiting for it.
class Lock {
public:
    void lock() {
        u32 expected = 0;
        if (!word_.compare_exchange_strong(expected, 1, std::memory_order_acquire)) {
            LockSlow();
        }
    }
    bool try_lock() {
        u32 expected = 0;
        return word_.compare_exchange_strong(expected, 1, std::memory_order_acquire);
    }
    void unlock() {
        if (word_.exchange(0, std::memory_order_release) == 2) {
            WakeOne(word_);
        }
    }

private:
    void LockSlow();
    std::atomic<u32> word_{0};
};

class Guard {
public:
    explicit Guard(Lock& l) : lock_(l) { lock_.lock(); }
    ~Guard() { lock_.unlock(); }
    Guard(const Guard&) = delete;
    Guard& operator=(const Guard&) = delete;

private:
    Lock& lock_;
};

// A waitable state or sequence for semaphores, event flags, event queues and condition variables.
// A waiter blocks on either its thread's wake event or its high-resolution deadline.
class WaitSignal {
public:
    WaitSignal() = default;
    WaitSignal(const WaitSignal&) = delete;
    WaitSignal& operator=(const WaitSignal&) = delete;
    WaitSignal(WaitSignal&&) = delete;
    WaitSignal& operator=(WaitSignal&&) = delete;

    u32 Load();
    bool Wait(u32 expected, u64 deadline);
    void SetAndWakeAll(u32 value);
    void IncrementAndWake(bool everyone);

private:
    struct Registration;
    void Wake(bool everyone); // lock_ held

    Lock lock_;
    std::atomic<u32> value_{0};
    Registration* waiters_ = nullptr;
    Registration** tail_ = &waiters_;
};

// ---------------------------------------------------------------------------------------------
// Threads
// ---------------------------------------------------------------------------------------------

// Scheduling constants of the PS4 (FreeBSD numbering). A lower priority number runs first.
inline constexpr s32 kSchedFifo = 1;
inline constexpr s32 kSchedOther = 2;
inline constexpr s32 kSchedRoundRobin = 3;
inline constexpr s32 kInheritSched = 4; // PTHREAD_INHERIT_SCHED; 0 = explicit
inline constexpr s32 kPrioHighest = 256;
inline constexpr s32 kPrioDefault = 700;
inline constexpr s32 kPrioLowest = 767;
inline constexpr s32 kPrioOtherDefault = 900;

inline constexpr u32 kAttrDetached = 1;
inline constexpr u32 kAttrScopeSystem = 2;

inline constexpr u64 kStackMin = 0x4000;       // PTHREAD_STACK_MIN: one PS4 page
inline constexpr u64 kStackDefault = 0x100000; // what a thread gets when the attribute says nothing
inline constexpr u64 kAllCoresMask = 0xFF;     // the PS4 has 8 cores

// What a ScePthreadAttr / pthread_attr_t handle points at. The game only holds the pointer.
struct ThreadAttr {
    s32 policy = kSchedOther;
    s32 inherit = kInheritSched;
    s32 priority = kPrioDefault;
    u32 flags = kAttrScopeSystem;
    void* stack_addr = nullptr;
    u64 stack_size = kStackDefault;
    u64 guard_size = 0x4000;
    u64 affinity = ~0ull; // PS4 core mask; all ones until somebody sets one (as libthr reports it)
    bool affinity_set = false;
};

inline constexpr u32 kKeysMax = 256; // PTHREAD_KEYS_MAX

struct KeyValue {
    void* value;
    u32 seqno; // generation of the key when the value was stored
};

// One scePthreadOnce call in progress on a thread; lives on that thread's stack.
struct OnceFrame {
    volatile u32* state;
    OnceFrame* previous;
};

// What a ScePthread / pthread_t is: the game holds the pointer and compares it, nothing else.
struct Pthread {
    static constexpr u32 kMagic = 0x44485450; // "PTHD"

    u32 magic = kMagic;
    Lock lock; // the fields other threads may touch: gt, attr, detached, joiner, finished, result

    GuestThread::Thread* gt = nullptr;      // the host thread while it runs; null afterwards
    GuestThread::Thread* gt_join = nullptr; // kept until the thread is joined or detached
    GuestThread::Entry entry = nullptr;
    void* arg = nullptr;
    void* result = nullptr;
    bool finished = false; // the thread function returned (or scePthreadExit ran) and cleanup is done
    bool detached = false;
    bool adopted = false;  // a thread we did not create (the main thread, a host thread)
    Pthread* joiner = nullptr;

    ThreadAttr attr;

    // Only the thread itself touches these.
    s32 rdlock_count = 0; // read locks held, see the rwlock functions
    KeyValue* keys = nullptr;
    s32 key_count = 0;    // keys with a non-null value
    OnceFrame* once_frames = nullptr;

    char name[32] = {};

    Pthread* next = nullptr; // list of live threads
    Pthread* previous = nullptr;
};

// The calling thread's record; created on the spot for a thread that did not come from
// scePthreadCreate (the game's main thread). Never null except when memory ran out.
Pthread* Self();
// Priority used to order waiters of objects created with the "by thread priority" attribute.
s32 SelfPriority();

// "sceKernel" form of an errno value; 0 stays 0.
constexpr s32 Sce(s32 errno_value) {
    return errno_value == 0 ? 0 : SceError(errno_value);
}

} // namespace Kernel::Sync
