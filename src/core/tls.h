// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <string>

#include "base/types.h"

// Thread-local storage for game code.
//
// On the PS4 the fs segment register points at the thread's control block, and compiled game code
// loads that pointer with "mov reg, fs:[0]". On Windows fs cannot be given a base that survives a
// context switch, so those instructions are rewritten when a module is loaded: the same 9-byte
// instruction with a gs prefix reads one of the thread's Windows TLS slots, where we keep the same
// pointer. Nothing else in the game's code changes.
//
// Layout per thread (x86-64 "variant II", what the game's linker assumed):
//
//     [ block of module N ] ... [ block of module 1 ] [ control block ]
//                                                      ^ thread pointer (tp)
//     tp[0] = tp (the game reads the pointer itself from offset 0)
//     tp[1], tp[2] = ours
//
// A module's variables are found at tp - StaticOffset(index) + offset_in_module.
namespace Tls {

struct ModuleTls {
    u64 image_addr; // address of the initialised part inside the mapped module
    u64 init_size;  // bytes to copy from image_addr
    u64 total_size; // bytes of the block (the rest is zero)
    u64 align;
};

bool Init(std::string* error); // takes the Windows TLS slot (must be one of the first 64)

// Adds a module's block to the layout and returns its index (1 = first module registered).
// All modules are registered before the first thread block is created.
u32 RegisterModule(const ModuleTls& m);
u64 StaticOffset(u32 index); // distance from tp down to the start of the module's block
u64 StaticSize();            // bytes below tp used by all blocks

void* CreateThreadBlock();        // new block for a thread, initialised; returns tp
void DestroyThreadBlock(void* tp);
void SetThreadPointer(void* tp);  // for the calling thread
void* ThreadPointer();

// What the PS4's __tls_get_addr returns for {module index, offset}, for the calling thread.
void* GetAddr(u64 module_index, u64 offset);

// Rewrites every "mov reg, fs:[0]" in [code, code + size). Returns how many were rewritten.
u32 PatchCode(u8* code, u64 size);

} // namespace Tls
