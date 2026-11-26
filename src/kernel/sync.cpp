// SPDX-License-Identifier: GPL-3.0-or-later
#include "kernel/sync_internal.h"

#include <cstdio>
#include <cstring>
#include <new>
#include <unordered_set>
#include <vector>

#include <windows.h>

#include "base/log.h"
#include "hle/hle.h"
#include "kernel/equeue.h"

// Sleeping, semaphores, event flags and event queues of the PS4 kernel, plus the blocking
// primitive the whole kernel layer is built on (declared in sync_internal.h).
//
// Facts this file rests on:
//
// * Time-outs of the sceKernel wait functions are a pointer to a 32-bit count of microseconds,
//   relative. Null waits for ever. On return the functions store the time that was left (0 after
//   a time-out).
// * A wait that ends because the object was deleted returns EACCES; a time-out returns ETIMEDOUT.
// * Event flags hold a 64-bit pattern. A waiter names the bits it wants, whether it wants all of
//   them (AND, 0x01) or any (OR, 0x02), and what to clear when it is satisfied: everything (0x10)
//   or only the bits it asked for (0x20).
// * An event queue is FreeBSD's kqueue. The game reads delivered events as struct kevent
//   (32 bytes, see kernel/equeue.h). A user event added with sceKernelAddUserEvent stays pending
//   after it was delivered (no EV_CLEAR) until it is deleted; the sources other libraries add
//   (flips, GPU end-of-pipe) are cleared by delivery.
namespace Kernel::Sync {

// ---------------------------------------------------------------------------------------------
// Time and blocking
// ---------------------------------------------------------------------------------------------

u64 MonotonicNs() {
    static const u64 frequency = [] {
        LARGE_INTEGER f;
        QueryPerformanceFrequency(&f);
        return static_cast<u64>(f.QuadPart);
    }();
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    const u64 ticks = static_cast<u64>(now.QuadPart);
    return (ticks / frequency) * 1'000'000'000ull + (ticks % frequency) * 1'000'000'000ull / frequency;
}

u64 DeadlineAfterNs(u64 nanoseconds) {
    const u64 now = MonotonicNs();
    return nanoseconds >= kNoDeadline - now ? kNoDeadline : now + nanoseconds;
}

u64 RemainingUs(u64 deadline) {
    if (deadline == kNoDeadline) {
        return ~0ull;
    }
    const u64 now = MonotonicNs();
    return deadline > now ? (deadline - now) / 1000 : 0;
}

namespace {

DWORD TimeoutMilliseconds(u64 nanoseconds) {
    const u64 ms = nanoseconds / 1'000'000 + (nanoseconds % 1'000'000 != 0);
    return ms >= INFINITE ? INFINITE - 1 : static_cast<DWORD>(ms);
}

} // namespace

bool WaitU32(const volatile u32* addr, u32 expected, u64 deadline) {
    DWORD milliseconds = INFINITE;
    if (deadline != kNoDeadline) {
        const u64 now = MonotonicNs();
        if (now >= deadline) {
            return *addr != expected;
        }
        milliseconds = TimeoutMilliseconds(deadline - now);
    }
    u32 compare = expected;
    if (WaitOnAddress(const_cast<volatile void*>(static_cast<const volatile void*>(addr)), &compare,
                      sizeof(compare), milliseconds)) {
        return true;
    }
    if (*addr != expected) {
        return true;
    }
    return deadline == kNoDeadline || MonotonicNs() < deadline;
}

void WakeOneU32(const volatile u32* addr) {
    WakeByAddressSingle(const_cast<void*>(static_cast<const volatile void*>(addr)));
}

void WakeAllU32(const volatile u32* addr) {
    WakeByAddressAll(const_cast<void*>(static_cast<const volatile void*>(addr)));
}

namespace {

struct ThreadWaitHandles {
    HANDLE timer = nullptr;
    HANDLE event = nullptr;
    bool timer_tried = false;

    HANDLE Timer() {
        if (!timer_tried) {
            timer_tried = true;
            timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                                           TIMER_MODIFY_STATE | SYNCHRONIZE);
        }
        return timer;
    }

    HANDLE Event() {
        if (event == nullptr) {
            event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        }
        return event;
    }

    ~ThreadWaitHandles() { Release(); }

    void Release() {
        if (timer != nullptr) {
            CloseHandle(timer);
            timer = nullptr;
        }
        if (event != nullptr) {
            CloseHandle(event);
            event = nullptr;
        }
        timer_tried = false;
    }
};

thread_local ThreadWaitHandles tl_wait_handles;

bool ArmTimer(HANDLE timer, u64 nanoseconds) {
    LARGE_INTEGER due;
    due.QuadPart = -static_cast<LONGLONG>(nanoseconds / 100 + (nanoseconds % 100 != 0));
    return SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE);
}

} // namespace

void SleepNs(u64 nanoseconds) {
    if (nanoseconds == 0) {
        SwitchToThread();
        return;
    }
    if (const HANDLE timer = tl_wait_handles.Timer(); timer != nullptr && ArmTimer(timer, nanoseconds)) {
        WaitForSingleObject(timer, INFINITE);
        return;
    }
    Sleep(TimeoutMilliseconds(nanoseconds));
}

void ReleaseThreadWaitHandles() {
    tl_wait_handles.Release();
}

struct WaitSignal::Registration {
    HANDLE event;
    Registration* next = nullptr;
};

u32 WaitSignal::Load() {
    // A waiter can own this signal on its stack. Finish waking it before it can return.
    Guard guard(lock_);
    return value_.load();
}

bool WaitSignal::Wait(u32 expected, u64 deadline) {
    if (value_.load() != expected) {
        return true;
    }
    if (deadline != kNoDeadline && MonotonicNs() >= deadline) {
        return value_.load() != expected;
    }
    const HANDLE event = tl_wait_handles.Event();
    if (event == nullptr) {
        return WaitWord(value_, expected, deadline);
    }
    ResetEvent(event); // a timeout may have won a race with a wake on the previous wait
    Registration registration{event};
    {
        Guard guard(lock_);
        if (value_.load() != expected) {
            return true;
        }
        *tail_ = &registration;
        tail_ = &registration.next;
    }

    DWORD result = WAIT_TIMEOUT;
    HANDLE armed_timer = nullptr;
    if (deadline == kNoDeadline) {
        result = WaitForSingleObject(event, INFINITE);
    } else {
        const HANDLE timer = tl_wait_handles.Timer();
        const u64 now = MonotonicNs();
        if (now < deadline) {
            const u64 remaining = deadline - now;
            if (timer != nullptr && ArmTimer(timer, remaining)) {
                armed_timer = timer;
                const HANDLE handles[] = {event, timer};
                result = WaitForMultipleObjects(2, handles, FALSE, INFINITE);
            } else {
                result = WaitForSingleObject(event, TimeoutMilliseconds(remaining));
            }
        }
    }
    const DWORD error = result == WAIT_FAILED ? GetLastError() : ERROR_SUCCESS;
    if (armed_timer != nullptr && result != WAIT_OBJECT_0 + 1) {
        CancelWaitableTimer(armed_timer);
    }

    {
        Guard guard(lock_);
        for (Registration** link = &waiters_; *link != nullptr; link = &(*link)->next) {
            if (*link == &registration) {
                *link = registration.next;
                if (*link == nullptr) {
                    tail_ = link;
                }
                break;
            }
        }
        if (result != WAIT_FAILED) {
            return result == WAIT_OBJECT_0 || value_.load() != expected ||
                   deadline == kNoDeadline || MonotonicNs() < deadline;
        }
    }
    LOG_WARN("kernel.sync", "wait for thread event failed (%lu); waiting on the state word", error);
    return WaitWord(value_, expected, deadline);
}

void WaitSignal::SetAndWakeAll(u32 value) {
    Guard guard(lock_);
    value_.store(value);
    Wake(true);
}

void WaitSignal::IncrementAndWake(bool everyone) {
    Guard guard(lock_);
    value_.fetch_add(1);
    Wake(everyone);
}

void WaitSignal::Wake(bool everyone) {
    while (waiters_ != nullptr) {
        Registration* waiter = waiters_;
        waiters_ = waiter->next;
        if (waiters_ == nullptr) {
            tail_ = &waiters_;
        }
        SetEvent(waiter->event);
        if (!everyone) {
            return;
        }
    }
    if (everyone) {
        WakeAll(value_);
    } else {
        WakeOne(value_);
    }
}

void Lock::LockSlow() {
    // 0 free, 1 held, 2 held with possible sleepers: once we had to wait we always leave 2
    // behind, so the unlocker knows to wake somebody.
    u32 seen = 1;
    if (!word_.compare_exchange_strong(seen, 2) && seen == 0) {
        seen = word_.exchange(2, std::memory_order_acquire);
    } else {
        seen = 2;
    }
    while (seen != 0) {
        WaitWord(word_, 2);
        seen = word_.exchange(2, std::memory_order_acquire);
    }
}

namespace {

constexpr const char* kLog = "kernel.sync";

// A thread asleep on one of the objects below. Lives on the waiting thread's stack.
struct Waiter {
    WaitSignal done;         // 0 waiting, 1 satisfied, 2 the object was deleted
    s32 need = 0;             // semaphore: tokens wanted
    u64 pattern = 0;          // event flag: bits wanted
    u32 mode = 0;
    u64 result = 0;           // event flag: the pattern at the moment the waiter was satisfied
};

void Remove(std::vector<Waiter*>& waiters, Waiter* w) {
    for (size_t i = 0; i < waiters.size(); ++i) {
        if (waiters[i] == w) {
            waiters.erase(waiters.begin() + static_cast<ptrdiff_t>(i));
            return;
        }
    }
}

u64 DeadlineFrom(const u32* timeout_us) {
    return timeout_us == nullptr ? kNoDeadline : DeadlineAfterUs(*timeout_us);
}

void StoreRemaining(u32* timeout_us, u64 deadline, bool timed_out) {
    if (timeout_us != nullptr) {
        const u64 left = timed_out ? 0 : RemainingUs(deadline);
        *timeout_us = left > 0xFFFFFFFFull ? 0xFFFFFFFFu : static_cast<u32>(left);
    }
}

// Objects are handed to the game as pointers; a set of the live ones tells a stale or foreign
// pointer from a real one without touching it.
template <typename T>
struct Registry {
    Lock lock;
    std::unordered_set<T*> live;

    void Add(T* object) {
        Guard guard(lock);
        live.insert(object);
    }
    bool Has(T* object) {
        Guard guard(lock);
        return live.count(object) != 0;
    }
    bool Take(T* object) {
        Guard guard(lock);
        return live.erase(object) != 0;
    }
};

// ---------------------------------------------------------------------------------------------
// Sleeping
// ---------------------------------------------------------------------------------------------

struct Ps4Timespec {
    s64 tv_sec;
    s64 tv_nsec;
};
static_assert(sizeof(Ps4Timespec) == 16);

// PS4 sceKernelUsleep: sleeps at least this many microseconds. Always succeeds.
PS4_ABI s32 sceKernelUsleep(u32 microseconds) {
    SleepNs(static_cast<u64>(microseconds) * 1000);
    return 0;
}

// POSIX nanosleep. Never interrupted here (no signals are delivered), so `remaining` is zeroed.
PS4_ABI s32 Nanosleep(const Ps4Timespec* request, Ps4Timespec* remaining) {
    if (request == nullptr || request->tv_sec < 0 || request->tv_nsec < 0 ||
        request->tv_nsec >= 1'000'000'000) {
        *GuestThread::Errno() = kEINVAL;
        return -1;
    }
    SleepNs(static_cast<u64>(request->tv_sec) * 1'000'000'000ull + static_cast<u64>(request->tv_nsec));
    if (remaining != nullptr) {
        *remaining = {0, 0};
    }
    return 0;
}

PS4_ABI s32 SchedYield() {
    SwitchToThread();
    return 0;
}

// ---------------------------------------------------------------------------------------------
// Semaphores
// ---------------------------------------------------------------------------------------------

struct Semaphore {
    Lock lock;
    char name[32] = {};
    s32 count = 0;
    s32 max = 0;
    std::vector<Waiter*> waiters; // arrival order
};

Registry<Semaphore>& Semaphores() {
    static auto* registry = new Registry<Semaphore>;
    return *registry;
}

// PS4 sceKernelCreateSema(out handle, name, attributes, initial count, maximum, options).
// The queueing attribute (FIFO 0x01 / by priority 0x02) is accepted; waiters are served in
// arrival order either way.
PS4_ABI s32 sceKernelCreateSema(Semaphore** out, const char* name, u32 attr, s32 initial, s32 max,
                                const void* options) {
    if (out == nullptr || name == nullptr || options != nullptr || initial < 0 || max <= 0 ||
        initial > max) {
        return Sce(kEINVAL);
    }
    auto* sema = new (std::nothrow) Semaphore;
    if (sema == nullptr) {
        return Sce(kENOMEM);
    }
    std::snprintf(sema->name, sizeof(sema->name), "%s", name);
    sema->count = initial;
    sema->max = max;
    Semaphores().Add(sema);
    *out = sema;
    LOG_DEBUG(kLog, "semaphore \"%s\" created: count %d of %d, attributes %#x", name, initial, max,
              attr);
    return 0;
}

// PS4 sceKernelWaitSema(handle, tokens wanted, time-out in microseconds or null).
PS4_ABI s32 sceKernelWaitSema(Semaphore* sema, s32 need, u32* timeout_us) {
    if (!Semaphores().Has(sema)) {
        return Sce(kESRCH);
    }
    if (need < 1 || need > sema->max) {
        return Sce(kEINVAL);
    }
    const u64 deadline = DeadlineFrom(timeout_us);
    Waiter waiter;
    waiter.need = need;
    {
        Guard guard(sema->lock);
        if (sema->waiters.empty() && sema->count >= need) {
            sema->count -= need;
            StoreRemaining(timeout_us, deadline, false);
            return 0;
        }
        if (timeout_us != nullptr && *timeout_us == 0) {
            return Sce(kETIMEDOUT);
        }
        sema->waiters.push_back(&waiter);
    }
    for (;;) {
        const u32 done = waiter.done.Load();
        if (done == 1) {
            StoreRemaining(timeout_us, deadline, false);
            return 0;
        }
        if (done == 2) {
            return Sce(kEACCES);
        }
        if (!waiter.done.Wait(0, deadline)) {
            // Timed out, unless a signal got in between: the object's lock decides. The object
            // may only be touched while it is still alive, and a deleted one has marked us.
            if (!Semaphores().Has(sema)) {
                waiter.done.Wait(0, kNoDeadline);
                continue;
            }
            Guard guard(sema->lock);
            if (waiter.done.Load() == 0) {
                Remove(sema->waiters, &waiter);
                StoreRemaining(timeout_us, deadline, true);
                return Sce(kETIMEDOUT);
            }
        }
    }
}

// PS4 sceKernelSignalSema(handle, tokens to add).
PS4_ABI s32 sceKernelSignalSema(Semaphore* sema, s32 count) {
    if (!Semaphores().Has(sema)) {
        return Sce(kESRCH);
    }
    Guard guard(sema->lock);
    if (count < 1 || sema->count + count > sema->max) {
        return Sce(kEINVAL);
    }
    sema->count += count;
    for (size_t i = 0; i < sema->waiters.size();) {
        Waiter* w = sema->waiters[i];
        if (w->need > sema->count) {
            ++i;
            continue;
        }
        sema->count -= w->need;
        sema->waiters.erase(sema->waiters.begin() + static_cast<ptrdiff_t>(i));
        w->done.SetAndWakeAll(1);
    }
    return 0;
}

// PS4 sceKernelDeleteSema: threads still waiting return EACCES.
PS4_ABI s32 sceKernelDeleteSema(Semaphore* sema) {
    if (!Semaphores().Take(sema)) {
        return Sce(kESRCH);
    }
    {
        Guard guard(sema->lock);
        for (Waiter* w : sema->waiters) {
            w->done.SetAndWakeAll(2);
        }
        sema->waiters.clear();
    }
    // The record is kept: a thread whose wait timed out at this very moment may still look
    // at it. These objects are few and small.
    return 0;
}

// ---------------------------------------------------------------------------------------------
// Event flags
// ---------------------------------------------------------------------------------------------

constexpr u32 kWaitAnd = 0x01;
constexpr u32 kWaitOr = 0x02;
constexpr u32 kWaitClearAll = 0x10;
constexpr u32 kWaitClearPattern = 0x20;
constexpr u32 kFlagAttrSingle = 0x10; // only one thread may wait at a time
constexpr u32 kFlagAttrMulti = 0x20;

struct EventFlag {
    Lock lock;
    char name[32] = {};
    u64 bits = 0;
    bool single = false;
    std::vector<Waiter*> waiters;
};

Registry<EventFlag>& EventFlags() {
    static auto* registry = new Registry<EventFlag>;
    return *registry;
}

bool Satisfied(u64 bits, u64 pattern, u32 mode) {
    return (mode & kWaitAnd) != 0 ? (bits & pattern) == pattern : (bits & pattern) != 0;
}

void ClearAfterWait(EventFlag* flag, u64 pattern, u32 mode) {
    if (mode & kWaitClearAll) {
        flag->bits = 0;
    } else if (mode & kWaitClearPattern) {
        flag->bits &= ~pattern;
    }
}

// PS4 sceKernelCreateEventFlag(out handle, name, attributes, initial pattern, options).
PS4_ABI s32 sceKernelCreateEventFlag(EventFlag** out, const char* name, u32 attr, u64 initial,
                                     const void* options) {
    if (out == nullptr || name == nullptr || options != nullptr) {
        return Sce(kEINVAL);
    }
    if (std::strlen(name) >= 32) {
        return Sce(kENAMETOOLONG);
    }
    auto* flag = new (std::nothrow) EventFlag;
    if (flag == nullptr) {
        return Sce(kENOMEM);
    }
    std::snprintf(flag->name, sizeof(flag->name), "%s", name);
    flag->bits = initial;
    flag->single = (attr & kFlagAttrSingle) != 0 && (attr & kFlagAttrMulti) == 0;
    EventFlags().Add(flag);
    *out = flag;
    LOG_DEBUG(kLog, "event flag \"%s\" created: pattern %#llx, attributes %#x", name, initial,
              attr);
    return 0;
}

// PS4 sceKernelSetEventFlag: ORs bits into the pattern and releases every waiter it satisfies.
PS4_ABI s32 sceKernelSetEventFlag(EventFlag* flag, u64 pattern) {
    if (!EventFlags().Has(flag)) {
        return Sce(kESRCH);
    }
    Guard guard(flag->lock);
    flag->bits |= pattern;
    for (size_t i = 0; i < flag->waiters.size();) {
        Waiter* w = flag->waiters[i];
        if (!Satisfied(flag->bits, w->pattern, w->mode)) {
            ++i;
            continue;
        }
        w->result = flag->bits;
        ClearAfterWait(flag, w->pattern, w->mode);
        flag->waiters.erase(flag->waiters.begin() + static_cast<ptrdiff_t>(i));
        w->done.SetAndWakeAll(1);
    }
    return 0;
}

// PS4 sceKernelWaitEventFlag(handle, bits wanted, mode, out pattern, time-out or null).
PS4_ABI s32 sceKernelWaitEventFlag(EventFlag* flag, u64 pattern, u32 mode, u64* result,
                                   u32* timeout_us) {
    if (!EventFlags().Has(flag)) {
        return Sce(kESRCH);
    }
    const u32 kind = mode & (kWaitAnd | kWaitOr);
    if (pattern == 0 || (kind != kWaitAnd && kind != kWaitOr) ||
        (mode & ~(kWaitAnd | kWaitOr | kWaitClearAll | kWaitClearPattern)) != 0) {
        return Sce(kEINVAL);
    }
    const u64 deadline = DeadlineFrom(timeout_us);
    Waiter waiter;
    waiter.pattern = pattern;
    waiter.mode = mode;
    {
        Guard guard(flag->lock);
        if (Satisfied(flag->bits, pattern, mode)) {
            if (result != nullptr) {
                *result = flag->bits;
            }
            ClearAfterWait(flag, pattern, mode);
            StoreRemaining(timeout_us, deadline, false);
            return 0;
        }
        if (flag->single && !flag->waiters.empty()) {
            return Sce(kEPERM);
        }
        if (timeout_us != nullptr && *timeout_us == 0) {
            if (result != nullptr) {
                *result = flag->bits;
            }
            return Sce(kETIMEDOUT);
        }
        flag->waiters.push_back(&waiter);
    }
    for (;;) {
        const u32 done = waiter.done.Load();
        if (done == 1) {
            if (result != nullptr) {
                *result = waiter.result;
            }
            StoreRemaining(timeout_us, deadline, false);
            return 0;
        }
        if (done == 2) {
            return Sce(kEACCES);
        }
        if (!waiter.done.Wait(0, deadline)) {
            if (!EventFlags().Has(flag)) {
                waiter.done.Wait(0, kNoDeadline);
                continue;
            }
            Guard guard(flag->lock);
            if (waiter.done.Load() == 0) {
                Remove(flag->waiters, &waiter);
                if (result != nullptr) {
                    *result = flag->bits;
                }
                StoreRemaining(timeout_us, deadline, true);
                return Sce(kETIMEDOUT);
            }
        }
    }
}

// PS4 sceKernelDeleteEventFlag: threads still waiting return EACCES.
PS4_ABI s32 sceKernelDeleteEventFlag(EventFlag* flag) {
    if (!EventFlags().Take(flag)) {
        return Sce(kESRCH);
    }
    {
        Guard guard(flag->lock);
        for (Waiter* w : flag->waiters) {
            w->done.SetAndWakeAll(2);
        }
        flag->waiters.clear();
    }
    // The record is kept: a thread whose wait timed out at this very moment may still look
    // at it. These objects are few and small.
    return 0;
}

// ---------------------------------------------------------------------------------------------
// Event queues
// ---------------------------------------------------------------------------------------------

constexpr u16 kEvAdd = 0x0001;
constexpr u16 kEvClear = 0x0020;

struct Source {
    Equeue::Event event{};
    bool pending = false;
    bool clear_on_delivery = false;
};

struct Queue {
    Lock lock;
    char name[32] = {};
    std::vector<Source> sources;
    WaitSignal signal; // bumped whenever something becomes pending or the queue dies
    std::atomic<u32> sleepers{0};
    bool deleted = false;

    Source* Find(u64 ident, s16 filter) {
        for (Source& s : sources) {
            if (s.event.ident == ident && s.event.filter == filter) {
                return &s;
            }
        }
        return nullptr;
    }
};

Registry<Queue>& Queues() {
    static auto* registry = new Registry<Queue>;
    return *registry;
}

bool AddSource(Queue* queue, u64 ident, s16 filter, void* udata, bool clear_on_delivery) {
    if (!Queues().Has(queue)) {
        return false;
    }
    Guard guard(queue->lock);
    Source* source = queue->Find(ident, filter);
    if (source == nullptr) {
        queue->sources.emplace_back();
        source = &queue->sources.back();
    }
    source->event.ident = ident;
    source->event.filter = filter;
    source->event.flags = static_cast<u16>(kEvAdd | (clear_on_delivery ? kEvClear : 0));
    source->event.fflags = 0;
    source->event.data = 0;
    source->event.udata = udata;
    source->pending = false;
    source->clear_on_delivery = clear_on_delivery;
    return true;
}

bool RemoveSource(Queue* queue, u64 ident, s16 filter) {
    if (!Queues().Has(queue)) {
        return false;
    }
    Guard guard(queue->lock);
    for (size_t i = 0; i < queue->sources.size(); ++i) {
        if (queue->sources[i].event.ident == ident && queue->sources[i].event.filter == filter) {
            queue->sources.erase(queue->sources.begin() + static_cast<ptrdiff_t>(i));
            return true;
        }
    }
    return false;
}

// Marks (ident, filter) pending on one queue. `udata` replaces the stored one when `set_udata`.
bool Fire(Queue* queue, u64 ident, s16 filter, s64 data, bool set_udata, void* udata) {
    {
        Guard guard(queue->lock);
        Source* source = queue->Find(ident, filter);
        if (source == nullptr) {
            return false;
        }
        source->event.data = data;
        if (set_udata) {
            source->event.udata = udata;
        }
        source->pending = true;
    }
    queue->signal.IncrementAndWake(true);
    return true;
}

// PS4 sceKernelCreateEqueue(out handle, name).
PS4_ABI s32 sceKernelCreateEqueue(Queue** out, const char* name) {
    if (out == nullptr || name == nullptr) {
        return Sce(kEINVAL);
    }
    if (std::strlen(name) >= 32) {
        return Sce(kENAMETOOLONG);
    }
    auto* queue = new (std::nothrow) Queue;
    if (queue == nullptr) {
        return Sce(kENOMEM);
    }
    std::snprintf(queue->name, sizeof(queue->name), "%s", name);
    Queues().Add(queue);
    *out = queue;
    LOG_DEBUG(kLog, "event queue \"%s\" created at %p", name, static_cast<void*>(queue));
    return 0;
}

// PS4 sceKernelDeleteEqueue. The memory of a queue is kept (queues are few and long-lived) so a
// thread that is still inside sceKernelWaitEqueue can notice the deletion safely.
PS4_ABI s32 sceKernelDeleteEqueue(Queue* queue) {
    if (!Queues().Take(queue)) {
        return Sce(kEBADF);
    }
    {
        Guard guard(queue->lock);
        queue->deleted = true;
        queue->sources.clear();
    }
    queue->signal.IncrementAndWake(true);
    return 0;
}

// PS4 sceKernelWaitEqueue(handle, out events, capacity, out count, time-out or null): blocks
// until at least one registered source is pending, then copies up to `capacity` events.
PS4_ABI s32 sceKernelWaitEqueue(Queue* queue, Equeue::Event* events, s32 capacity, s32* out_count,
                                u32* timeout_us) {
    if (out_count != nullptr) {
        *out_count = 0;
    }
    if (!Queues().Has(queue)) {
        return Sce(kEBADF);
    }
    if (events == nullptr) {
        return Sce(kEFAULT);
    }
    if (capacity < 1) {
        return Sce(kEINVAL);
    }
    const u64 deadline = DeadlineFrom(timeout_us);
    for (;;) {
        const u32 seen = queue->signal.Load();
        s32 count = 0;
        {
            Guard guard(queue->lock);
            if (queue->deleted) {
                return Sce(kEBADF);
            }
            for (Source& source : queue->sources) {
                if (!source.pending) {
                    continue;
                }
                if (count == capacity) {
                    break;
                }
                events[count++] = source.event;
                if (source.clear_on_delivery) {
                    source.pending = false;
                }
            }
        }
        if (count != 0) {
            if (out_count != nullptr) {
                *out_count = count;
            }
            return 0;
        }
        if (!queue->signal.Wait(seen, deadline)) {
            return Sce(kETIMEDOUT);
        }
    }
}

// PS4 sceKernelAddUserEvent(handle, id): a source the game fires itself.
PS4_ABI s32 sceKernelAddUserEvent(Queue* queue, s32 id) {
    return AddSource(queue, static_cast<u64>(static_cast<s64>(id)), Equeue::kFilterUser, nullptr,
                     false)
               ? 0
               : Sce(kEBADF);
}

PS4_ABI s32 sceKernelDeleteUserEvent(Queue* queue, s32 id) {
    if (!Queues().Has(queue)) {
        return Sce(kEBADF);
    }
    return RemoveSource(queue, static_cast<u64>(static_cast<s64>(id)), Equeue::kFilterUser)
               ? 0
               : Sce(kENOENT);
}

// PS4 sceKernelTriggerUserEvent(handle, id, udata): the waiter receives this udata.
PS4_ABI s32 sceKernelTriggerUserEvent(Queue* queue, s32 id, void* udata) {
    if (!Queues().Has(queue)) {
        return Sce(kEBADF);
    }
    return Fire(queue, static_cast<u64>(static_cast<s64>(id)), Equeue::kFilterUser, 0, true, udata)
               ? 0
               : Sce(kENOENT);
}

HLE_FUNCTION("libkernel", "sceKernelUsleep", sceKernelUsleep);
HLE_FUNCTION("libkernel", "nanosleep", Nanosleep);
HLE_FUNCTION("libkernel", "sched_yield", SchedYield);
HLE_FUNCTION("libkernel", "sceKernelCreateSema", sceKernelCreateSema);
HLE_FUNCTION("libkernel", "sceKernelDeleteSema", sceKernelDeleteSema);
HLE_FUNCTION("libkernel", "sceKernelWaitSema", sceKernelWaitSema);
HLE_FUNCTION("libkernel", "sceKernelSignalSema", sceKernelSignalSema);
HLE_FUNCTION("libkernel", "sceKernelCreateEventFlag", sceKernelCreateEventFlag);
HLE_FUNCTION("libkernel", "sceKernelDeleteEventFlag", sceKernelDeleteEventFlag);
HLE_FUNCTION("libkernel", "sceKernelSetEventFlag", sceKernelSetEventFlag);
HLE_FUNCTION("libkernel", "sceKernelWaitEventFlag", sceKernelWaitEventFlag);
HLE_FUNCTION("libkernel", "sceKernelCreateEqueue", sceKernelCreateEqueue);
HLE_FUNCTION("libkernel", "sceKernelDeleteEqueue", sceKernelDeleteEqueue);
HLE_FUNCTION("libkernel", "sceKernelWaitEqueue", sceKernelWaitEqueue);
HLE_FUNCTION("libkernel", "sceKernelAddUserEvent", sceKernelAddUserEvent);
HLE_FUNCTION("libkernel", "sceKernelDeleteUserEvent", sceKernelDeleteUserEvent);
HLE_FUNCTION("libkernel", "sceKernelTriggerUserEvent", sceKernelTriggerUserEvent);

} // namespace
} // namespace Kernel::Sync

// What other libraries use (kernel/equeue.h).
namespace Kernel::Equeue {

bool Register(Handle queue, u64 ident, s16 filter, void* udata) {
    return Sync::AddSource(static_cast<Sync::Queue*>(queue), ident, filter, udata, true);
}

bool Unregister(Handle queue, u64 ident, s16 filter) {
    return Sync::RemoveSource(static_cast<Sync::Queue*>(queue), ident, filter);
}

u32 Trigger(u64 ident, s16 filter, s64 data) {
    // Copy the list of queues first: firing takes each queue's own lock.
    std::vector<Sync::Queue*> queues;
    {
        Sync::Guard guard(Sync::Queues().lock);
        queues.assign(Sync::Queues().live.begin(), Sync::Queues().live.end());
    }
    u32 delivered = 0;
    for (Sync::Queue* queue : queues) {
        if (Sync::Fire(queue, ident, filter, data, false, nullptr)) {
            ++delivered;
        }
    }
    return delivered;
}

} // namespace Kernel::Equeue
