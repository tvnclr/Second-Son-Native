// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <string>

#include "base/types.h"

// Threads that run game code. Each one is a Windows thread with its own thread-local block for the
// game (see core/tls.h) and a small record of ours. The PS4 thread functions (scePthread*) are
// built on top of this in src/kernel.
//
// Game code always runs on the stack Windows gave the thread: Windows checks the stack limits it
// knows when it delivers an exception, so we do not switch to stacks allocated elsewhere.
namespace GuestThread {

struct Thread; // opaque

using Entry = PS4_ABI void* (*)(void*);

struct Params {
    Entry entry = nullptr;
    void* arg = nullptr;
    u64 stack_size = 0;      // 0 = default (2 MiB)
    const char* name = "";   // copied
};

// Starts a thread running entry(arg). Returns null and fills `error` on failure.
Thread* Create(const Params& params, std::string* error = nullptr);
// Makes the calling host thread a guest thread (the game's main thread). Idempotent.
Thread* AdoptCurrent(const char* name);

Thread* Current();           // null on host threads that never became guest threads
u32 Id(const Thread* t);     // small unique number, main thread = 1
const char* Name(const Thread* t);
void SetName(Thread* t, const char* name);

// Waits for the thread to end and returns what its entry returned (or what it passed to Exit).
// A thread is joined at most once; after Join or Detach the pointer must not be used again once
// the thread has ended.
bool Join(Thread* t, void** result);
void Detach(Thread* t);
[[noreturn]] void Exit(void* result); // ends the calling guest thread

s32* Errno();                // the calling thread's errno cell (what the PS4's __error returns)
void*& UserData(Thread* t);  // one pointer for the layer above (the pthread object)
void* NativeHandle(Thread* t); // Windows HANDLE, for priority and affinity
u64 StackBase(const Thread* t); // highest address of the stack
u64 StackSize(const Thread* t);

} // namespace GuestThread
