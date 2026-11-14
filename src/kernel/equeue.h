// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "base/types.h"

// Event queues as other libraries see them. The game creates a queue with sceKernelCreateEqueue
// and blocks in sceKernelWaitEqueue; libraries such as video out and the graphics driver add event
// sources to the game's queue and fire them (a flip finished, the GPU reached the end of a command
// buffer). The queue itself, and the functions the game calls, live in src/kernel/sync.cpp.
namespace Kernel::Equeue {

// SceKernelEqueue as the game holds it: an opaque pointer handed out by sceKernelCreateEqueue.
using Handle = void*;

// One delivered event, in the layout the game reads (the PS4's struct kevent).
struct Event {
    u64 ident;
    s16 filter;
    u16 flags;
    u32 fflags;
    s64 data;
    void* udata;
};
static_assert(sizeof(Event) == 32);

inline constexpr s16 kFilterRead = -1;
inline constexpr s16 kFilterWrite = -2;
inline constexpr s16 kFilterTimer = -7;
inline constexpr s16 kFilterUser = -11;
inline constexpr s16 kFilterVideoOut = -13;
inline constexpr s16 kFilterGraphicsCore = -14;
inline constexpr s16 kFilterHrTimer = -15;

// Adds the source (ident, filter) to a queue; `udata` comes back in Event::udata when it fires.
// Returns false when `queue` is not a live queue.
bool Register(Handle queue, u64 ident, s16 filter, void* udata);
bool Unregister(Handle queue, u64 ident, s16 filter);

// Fires (ident, filter) on every queue that registered it: the event becomes pending with this
// `data` and one waiter per queue wakes up. Returns how many queues received it.
u32 Trigger(u64 ident, s16 filter, s64 data);

} // namespace Kernel::Equeue
