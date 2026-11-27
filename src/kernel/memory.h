// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <string>
#include <vector>

#include "base/types.h"

// The memory the game obtained through the PS4 kernel functions (src/kernel/memory.cpp).
namespace Kernel::Memory {

// PS4 protection bits. The CPU bits equal AddrSpace::Prot; the GPU bits say the graphics chip may
// read or write the pages, which on the PS4 is the same physical memory.
inline constexpr u32 kProtCpuRead = 0x01;
inline constexpr u32 kProtCpuWrite = 0x02;
inline constexpr u32 kProtCpuExec = 0x04;
inline constexpr u32 kProtGpuRead = 0x10;
inline constexpr u32 kProtGpuWrite = 0x20;

inline constexpr s64 kNotDirect = -1;

struct Mapping {
    u64 address = 0;
    u64 size = 0;
    u32 prot = 0;                    // PS4 bits as the game gave them
    s64 direct_offset = kNotDirect;  // offset inside the direct memory pool, or kNotDirect
    s32 memory_type = 0;             // direct memory type given at allocation
    bool reserved_only = false;      // address range without memory behind it
    char name[32] = {};
};

// The mapping that holds `address`, if any.
bool Find(u64 address, Mapping* out);
// Whether [address, address + size) lies inside one mapping with memory behind it. The renderer
// asks this for every resource of every draw: each thread remembers the last few ranges it
// found, which hold until a mapping is cut, removed or added (then all are asked about again).
bool Readable(u64 address, u64 size);
// Every mapping, ordered by address (a copy).
std::vector<Mapping> All();
// How many times the list of mappings changed (cut, removed, added) so far.
u64 Changes();
// The replay (src/core/replay.cpp): a recorded mapping made again at its address (zero-filled, a
// flexible one: the direct memory pool is not rebuilt); a range unmapped; a range's protection.
bool Restore(const Mapping& mapping);
void Remove(u64 address, u64 size);
void Reprotect(u64 address, u64 size, u32 prot);
// One line per mapping at Info, for the end-of-run report.
void LogReport();

} // namespace Kernel::Memory
