// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <string>

#include "base/types.h"

// The game's address space. Game pointers are plain host pointers: the game runs inside this
// process and sees memory at the same addresses we do. Three fixed areas are reserved when the
// program starts (address space only, no memory behind it):
//
//   image area    0x8'0000'0000 .. 0x9'0000'0000   eboot.bin at its start, then the game's libraries.
//                                                  Same base other tools use, so addresses found in
//                                                  analyses ("0x8001eff00") are valid here.
//   runtime area  0x9'0000'0000 .. 0xA'0000'0000   memory of ours that the game can reach: import
//                                                  stubs, thread-local blocks, placeholder objects.
//   arena         0x10'0000'0000 .. 0x50'0000'0000 everything the game allocates through the kernel
//                                                  functions (direct memory, flexible memory, mmap).
//
// All of it sits below 2^40: the PS4's graphics structures store addresses in 40-bit fields.
// A reserved range holds no memory until it is committed. Sizes and addresses are multiples of the
// PS4 page (16 KiB); Windows pages are 4 KiB, so that always fits.
namespace AddrSpace {

constexpr u64 kPageSize = 0x4000;
constexpr u64 kImageBase = 0x8'0000'0000ull;
constexpr u64 kImageSize = 0x1'0000'0000ull;
constexpr u64 kRuntimeBase = 0x9'0000'0000ull;
constexpr u64 kRuntimeSize = 0x1'0000'0000ull;
constexpr u64 kArenaBase = 0x10'0000'0000ull;
constexpr u64 kArenaSize = 0x40'0000'0000ull;

// CPU access bits, same values as the PS4's protection flags (GPU bits 0x10 / 0x20 are ignored here).
enum Prot : u32 { kNone = 0, kRead = 1, kWrite = 2, kExec = 4 };

// Reserves the three areas. Must run before anything else allocates much: first thing in main().
bool Init(std::string* error);

// Reserves `size` bytes of address space and returns the address, or 0.
//   hint == 0                 the lowest free range of the arena that fits, aligned to `align`
//   hint != 0, fixed == false at `hint` if free, else the lowest free range above it, else any
//   fixed == true             exactly at `hint` (which may lie in any of the three areas, or outside
//                             them); fails when part of the range is already reserved
// `align` is a power of two; values below kPageSize are raised to it.
u64 Reserve(u64 hint, u64 size, u64 align, bool fixed);
// Bump allocation inside the runtime area, for host-owned memory. Never freed individually.
u64 ReserveRuntime(u64 size, u64 align);

bool Commit(u64 addr, u64 size, u32 prot);  // zero-filled memory with these access rights
bool Protect(u64 addr, u64 size, u32 prot); // committed pages only
bool Decommit(u64 addr, u64 size);          // gives the memory back; the range stays reserved
bool Release(u64 addr, u64 size);           // decommits and frees the address range
bool IsReserved(u64 addr, u64 size);        // the whole range is reserved

// Written pages. The arena is reserved so that Windows notes every 4 KiB page that gets written
// ("write watch": kept by the memory manager itself, no exception reaches the writing thread).
// The GPU view uses it to keep its copy of the game's memory current.
// Whether the notes are kept (false when Windows refused the arena with them).
bool TracksWrites();
// The pages of [start, start + size), inside the arena, written since they were last taken: up to
// `capacity` addresses into `pages`, ascending; returns how many. The pages returned are forgotten.
// Pass success to distinguish an empty answer from a failed question.
size_t TakeWrittenPages(u64 start, u64 size, u64* pages, size_t capacity, bool* success = nullptr);
// The same without forgetting them: the pages stay noted as written (a later Take finds them too).
size_t PeekWrittenPages(u64 start, u64 size, u64* pages, size_t capacity);
// How many pages of the range were written since they were last taken (up to 64), keeping the notes.
// Pass success to distinguish an empty answer from a failed question.
size_t CountWrittenPages(u64 start, u64 size, bool* success = nullptr);
// Forgets every written page of the range.
void ForgetWrittenPages(u64 start, u64 size);
// The replay's recorder (src/core/replay.cpp): told of every page Take or Forget clears, so that it
// still knows them as written since its last look. nullptr: nobody is told (the usual case).
using TakenHook = void (*)(const u64* pages, size_t count);
void SetTakenHook(TakenHook hook);

// Safety cap for a development machine that is in use: Commit fails once the total would pass it.
void SetCommitLimit(u64 bytes); // default 12 GB
struct Stats {
    u64 reserved;
    u64 committed;
    u64 commit_limit;
};
Stats GetStats();

} // namespace AddrSpace
