// SPDX-License-Identifier: GPL-3.0-or-later
#include "kernel/memory.h"

#include <atomic>
#include <bit>
#include <cstdio>
#include <cstring>
#include <map>

#include "base/log.h"
#include "core/addrspace.h"
#include "core/guest_thread.h"
#include "hle/hle.h"
#include "kernel/errors.h"
#include "kernel/sync_internal.h"

// Memory functions of the PS4 kernel.
//
// Facts this file rests on:
//
// * The PS4 page is 16 KiB; sizes and alignments of the sceKernel functions are multiples of it.
// * "Direct memory" is physical memory the game allocates by offset (sceKernelAllocateDirectMemory)
//   and then maps wherever it wants (sceKernelMapDirectMemory). "Flexible memory" is ordinary
//   anonymous memory. A base PS4 gives a game about 4.8 GB of direct and 448 MB of flexible
//   memory (the exact split depends on the game's process parameters; not enforced here).
// * mmap flags: FIXED 0x10, NO_OVERWRITE 0x80, VOID 0x100 (address range only), STACK 0x400,
//   ANON 0x1000. Protection bits: CPU read 1, write 2, execute 4, GPU read 0x10, write 0x20.
// * sceKernel functions return 0 or 0x80020000 | errno; mmap returns the address or -1 with errno.
//
// Not covered yet: two live mappings of the same direct memory do not share bytes (logged when it
// happens), and direct memory does not keep its contents across an unmap. Files cannot be mapped.
namespace Kernel::Memory {
namespace {

constexpr const char* kLog = "kernel.mem";

constexpr u64 kPage = AddrSpace::kPageSize;
constexpr u64 kDirectMemorySize = 4800_MB;

constexpr u32 kMapFixed = 0x10;
constexpr u32 kMapNoOverwrite = 0x80;
constexpr u32 kMapVoid = 0x100;
constexpr u32 kMapAnon = 0x1000;

struct DirectBlock {
    u64 size;
    s32 type;
};

struct State {
    Sync::Lock lock;
    std::map<u64, Mapping> mappings;     // by address
    std::map<u64, DirectBlock> direct;   // allocated direct memory, by offset
};

State& GetState() {
    static State* state = new State;
    return *state;
}

// Counts the changes to the list of mappings (cut, removed, added): the ranges Readable
// remembers hold only while it stays the same.
std::atomic<u64> g_mapping_changes{1};

// Host access rights for PS4 protection bits. Memory only the GPU may touch still has to be
// readable and writable by us, because this program plays the GPU's part.
u32 HostProt(u32 prot) {
    u32 host = prot & (kProtCpuRead | kProtCpuWrite | kProtCpuExec);
    if (host & kProtCpuWrite) {
        host |= kProtCpuRead;
    }
    if (prot & (kProtGpuRead | kProtGpuWrite)) {
        host |= AddrSpace::kRead | AddrSpace::kWrite;
    }
    return host;
}

// Cuts the mappings so that none straddles `address`. Caller holds the lock.
void SplitAt(State& state, u64 address) {
    auto it = state.mappings.upper_bound(address);
    if (it == state.mappings.begin()) {
        return;
    }
    --it;
    Mapping& low = it->second;
    if (low.address >= address || low.address + low.size <= address) {
        return;
    }
    Mapping high = low;
    high.address = address;
    high.size = low.address + low.size - address;
    if (high.direct_offset != kNotDirect) {
        high.direct_offset += static_cast<s64>(address - low.address);
    }
    low.size = address - low.address;
    state.mappings.emplace(address, high);
    g_mapping_changes.fetch_add(1, std::memory_order_release);
}

// Forgets the mappings inside [address, address + size). Caller holds the lock.
void EraseRange(State& state, u64 address, u64 size) {
    g_mapping_changes.fetch_add(1, std::memory_order_release);
    SplitAt(state, address);
    SplitAt(state, address + size);
    auto it = state.mappings.lower_bound(address);
    while (it != state.mappings.end() && it->first < address + size) {
        it = state.mappings.erase(it);
    }
}

// Common path of every mapping call. `*in_out` holds the wanted address (0 = anywhere).
s32 Map(u64* in_out, u64 size, u32 prot, u32 flags, u64 alignment, s64 direct_offset,
        s32 memory_type, const char* name) {
    if (size == 0 || (size & (kPage - 1)) != 0) {
        return kEINVAL;
    }
    if (alignment == 0) {
        alignment = kPage;
    }
    if (!std::has_single_bit(alignment) || alignment < kPage) {
        return kEINVAL;
    }
    const u64 wanted = *in_out;
    const bool fixed = (flags & kMapFixed) != 0;
    if (fixed && (wanted == 0 || (wanted & (kPage - 1)) != 0)) {
        return kEINVAL;
    }
    const bool reserve_only = (flags & kMapVoid) != 0;

    State& state = GetState();
    Sync::Guard guard(state.lock);
    u64 address = 0;
    if (fixed) {
        if (AddrSpace::Reserve(wanted, size, kPage, true) == wanted) {
            address = wanted;
        } else if (AddrSpace::IsReserved(wanted, size)) {
            // Over something the game mapped or reserved before: replace it, unless it asked
            // not to.
            auto it = state.mappings.lower_bound(wanted);
            const bool occupied_after = it != state.mappings.end() && it->first < wanted + size &&
                                        !it->second.reserved_only;
            bool occupied_before = false;
            if (it != state.mappings.begin()) {
                const Mapping& previous = std::prev(it)->second;
                occupied_before = previous.address + previous.size > wanted &&
                                  !previous.reserved_only;
            }
            if ((flags & kMapNoOverwrite) != 0 && (occupied_after || occupied_before)) {
                return kENOMEM;
            }
            AddrSpace::Decommit(wanted, size);
            EraseRange(state, wanted, size);
            address = wanted;
        } else {
            LOG_WARN(kLog, "fixed mapping at %#llx (%#llx bytes) is not possible here", wanted,
                     size);
            return kENOMEM;
        }
    } else {
        address = AddrSpace::Reserve(wanted, size, alignment, false);
        if (address == 0) {
            return kENOMEM;
        }
    }
    if (!reserve_only && !AddrSpace::Commit(address, size, HostProt(prot))) {
        LOG_ERROR(kLog, "no memory for a mapping of %#llx bytes at %#llx (commit limit?)", size,
                  address);
        if (!fixed) {
            AddrSpace::Release(address, size);
        }
        return kENOMEM;
    }

    if (direct_offset != kNotDirect) {
        for (const auto& [other_address, other] : state.mappings) {
            if (other.direct_offset != kNotDirect &&
                other.direct_offset < direct_offset + static_cast<s64>(size) &&
                direct_offset < other.direct_offset + static_cast<s64>(other.size)) {
                LOG_WARN(kLog,
                         "direct memory %#llx..%#llx is mapped a second time (at %#llx and at "
                         "%#llx): the two views do not share bytes yet",
                         static_cast<u64>(direct_offset), static_cast<u64>(direct_offset) + size,
                         other_address, address);
                break;
            }
        }
    }

    Mapping mapping;
    mapping.address = address;
    mapping.size = size;
    mapping.prot = prot;
    mapping.direct_offset = direct_offset;
    mapping.memory_type = memory_type;
    mapping.reserved_only = reserve_only;
    std::snprintf(mapping.name, sizeof(mapping.name), "%s", name != nullptr ? name : "");
    state.mappings[address] = mapping;
    g_mapping_changes.fetch_add(1, std::memory_order_release);
    *in_out = address;
    LOG_DEBUG(kLog, "mapped %#llx..%#llx prot %#x flags %#x %s%s \"%s\"", address, address + size,
              prot, flags, reserve_only ? "(range only) " : "",
              direct_offset != kNotDirect ? "direct" : "flexible", mapping.name);
    return 0;
}

s32 Unmap(u64 address, u64 size) {
    if (size == 0 || (address & (kPage - 1)) != 0) {
        return kEINVAL;
    }
    size = AlignUp(size, kPage);
    State& state = GetState();
    Sync::Guard guard(state.lock);
    // Each mapping inside the range is given back on its own: the range may have holes (a piece
    // unmapped before) or run past the last mapping, and AddrSpace::Release refuses a range that
    // is not all reserved. Parts with no mapping of ours are left alone.
    SplitAt(state, address);
    SplitAt(state, address + size);
    bool all_ours = true;
    for (auto it = state.mappings.lower_bound(address); it != state.mappings.end() && it->first < address + size;
         ++it) {
        all_ours &= AddrSpace::Release(it->second.address, it->second.size);
    }
    EraseRange(state, address, size);
    if (!all_ours) {
        LOG_DEBUG(kLog, "unmap of %#llx..%#llx: a mapping in it could not be given back", address, address + size);
    }
    return 0;
}

// ---------------------------------------------------------------------------------------------
// PS4 functions
// ---------------------------------------------------------------------------------------------

// PS4 getpagesize.
PS4_ABI s32 GetPageSize() {
    return static_cast<s32>(kPage);
}

// PS4 sceKernelGetDirectMemorySize: bytes of direct memory a game can allocate.
PS4_ABI u64 sceKernelGetDirectMemorySize() {
    return kDirectMemorySize;
}

// PS4 sceKernelAllocateDirectMemory(search start, search end, length, alignment, type, out
// offset): finds a free piece of direct memory between the two offsets.
PS4_ABI s32 sceKernelAllocateDirectMemory(s64 search_start, s64 search_end, u64 length,
                                          u64 alignment, s32 type, s64* out_offset) {
    if (search_start < 0 || search_end < 0 || length == 0 || (length & (kPage - 1)) != 0 ||
        (alignment != 0 && (!std::has_single_bit(alignment) || (alignment & (kPage - 1)) != 0)) ||
        type < 0 || type > 10 || out_offset == nullptr) {
        return Sync::Sce(kEINVAL);
    }
    if (alignment == 0) {
        alignment = kPage;
    }
    const u64 limit = static_cast<u64>(search_end) < kDirectMemorySize
                          ? static_cast<u64>(search_end)
                          : kDirectMemorySize;
    State& state = GetState();
    Sync::Guard guard(state.lock);
    u64 candidate = AlignUp(static_cast<u64>(search_start), alignment);
    for (const auto& [offset, block] : state.direct) {
        if (offset + block.size <= candidate) {
            continue;
        }
        if (candidate + length <= offset) {
            break;
        }
        candidate = AlignUp(offset + block.size, alignment);
    }
    if (candidate + length > limit) {
        LOG_WARN(kLog, "no direct memory for %#llx bytes between %#llx and %#llx", length,
                 static_cast<u64>(search_start), static_cast<u64>(search_end));
        return Sync::Sce(kEAGAIN);
    }
    state.direct[candidate] = DirectBlock{length, type};
    *out_offset = static_cast<s64>(candidate);
    LOG_INFO(kLog, "direct memory allocated: %#llx..%#llx (%llu MiB), type %d", candidate,
             candidate + length, length >> 20, type);
    return 0;
}

// PS4 sceKernelReleaseDirectMemory(offset, length). Mappings of it are not touched.
PS4_ABI s32 sceKernelReleaseDirectMemory(s64 offset, u64 length) {
    State& state = GetState();
    Sync::Guard guard(state.lock);
    const u64 begin = static_cast<u64>(offset);
    const u64 end = begin + length;
    for (auto it = state.direct.begin(); it != state.direct.end();) {
        const u64 block_begin = it->first;
        const u64 block_end = block_begin + it->second.size;
        if (block_end <= begin || block_begin >= end) {
            ++it;
            continue;
        }
        const DirectBlock block = it->second;
        it = state.direct.erase(it);
        if (block_begin < begin) {
            state.direct[block_begin] = DirectBlock{begin - block_begin, block.type};
        }
        if (block_end > end) {
            state.direct[end] = DirectBlock{block_end - end, block.type};
        }
    }
    return 0;
}

// PS4 sceKernelMapDirectMemory(in/out address, length, protection, flags, direct offset,
// alignment).
PS4_ABI s32 sceKernelMapDirectMemory(u64* in_out_address, u64 length, s32 prot, s32 flags,
                                     s64 direct_offset, u64 alignment) {
    if (in_out_address == nullptr || direct_offset < 0 || (direct_offset & (kPage - 1)) != 0) {
        return Sync::Sce(kEINVAL);
    }
    s32 type = 0;
    {
        State& state = GetState();
        Sync::Guard guard(state.lock);
        auto it = state.direct.upper_bound(static_cast<u64>(direct_offset));
        if (it != state.direct.begin()) {
            --it;
            if (it->first + it->second.size > static_cast<u64>(direct_offset)) {
                type = it->second.type;
            }
        }
    }
    const s32 result = Map(in_out_address, length, static_cast<u32>(prot),
                           static_cast<u32>(flags), alignment, direct_offset, type, "direct");
    if (result == 0) {
        LOG_INFO(kLog, "direct memory %#llx mapped at %#llx..%#llx, prot %#x, flags %#x",
                 static_cast<u64>(direct_offset), *in_out_address, *in_out_address + length, prot,
                 flags);
    }
    return Sync::Sce(result);
}

// PS4 sceKernelMapNamedFlexibleMemory(in/out address, length, protection, flags, name).
PS4_ABI s32 sceKernelMapNamedFlexibleMemory(u64* in_out_address, u64 length, s32 prot, s32 flags,
                                            const char* name) {
    if (in_out_address == nullptr) {
        return Sync::Sce(kEINVAL);
    }
    const s32 result = Map(in_out_address, length, static_cast<u32>(prot),
                           static_cast<u32>(flags), 0, kNotDirect, 0, name);
    if (result == 0) {
        LOG_INFO(kLog, "flexible memory \"%s\" mapped at %#llx..%#llx, prot %#x",
                 name != nullptr ? name : "", *in_out_address, *in_out_address + length, prot);
    }
    return Sync::Sce(result);
}

// POSIX mmap as the game's C library uses it: anonymous memory only.
PS4_ABI void* Mmap(void* address, u64 length, s32 prot, s32 flags, s32 fd, s64 offset) {
    if (fd != -1 && (static_cast<u32>(flags) & kMapAnon) == 0) {
        LOG_WARN(kLog, "mmap of file descriptor %d (offset %#llx) is not supported", fd,
                 static_cast<u64>(offset));
        *GuestThread::Errno() = kENODEV;
        return reinterpret_cast<void*>(~0ull);
    }
    u64 in_out = reinterpret_cast<u64>(address);
    const s32 result = Map(&in_out, AlignUp(length, kPage), static_cast<u32>(prot),
                           static_cast<u32>(flags), 0, kNotDirect, 0, "mmap");
    if (result != 0) {
        *GuestThread::Errno() = result;
        return reinterpret_cast<void*>(~0ull);
    }
    return reinterpret_cast<void*>(in_out);
}

// POSIX msync: nothing to write back, mappings are anonymous.
PS4_ABI s32 Msync(void*, u64, s32) {
    return 0;
}

// PS4 sceKernelMunmap(address, length).
PS4_ABI s32 sceKernelMunmap(u64 address, u64 length) {
    return Sync::Sce(Unmap(address, length));
}

// PS4 sceKernelMprotect(address, length, protection): whole 16 KiB pages around the range.
PS4_ABI s32 sceKernelMprotect(u64 address, u64 length, s32 prot) {
    const u64 begin = AlignDown(address, kPage);
    const u64 size = AlignUp(length + (address - begin), kPage);
    if (size == 0) {
        return 0;
    }
    State& state = GetState();
    Sync::Guard guard(state.lock);
    SplitAt(state, begin);
    SplitAt(state, begin + size);
    bool any = false;
    for (auto it = state.mappings.lower_bound(begin);
         it != state.mappings.end() && it->first < begin + size; ++it) {
        Mapping& mapping = it->second;
        if (mapping.reserved_only) {
            continue;
        }
        any = true;
        if (mapping.prot != static_cast<u32>(prot)) { // a change of the list (the replay's recorder)
            g_mapping_changes.fetch_add(1, std::memory_order_release);
        }
        mapping.prot = static_cast<u32>(prot);
        if (!AddrSpace::Protect(mapping.address, mapping.size,
                                HostProt(static_cast<u32>(prot)))) {
            LOG_WARN(kLog, "mprotect of %#llx..%#llx to %#x failed", mapping.address,
                     mapping.address + mapping.size, prot);
        }
    }
    if (!any) {
        // Not one of the game's own mappings: for example its program image.
        if (!AddrSpace::Protect(begin, size, HostProt(static_cast<u32>(prot)))) {
            LOG_WARN(kLog, "mprotect of %#llx..%#llx (not a mapping of the game) failed", begin,
                     begin + size);
            return Sync::Sce(kEINVAL);
        }
    }
    return 0;
}

// PS4 sceKernelMlock: memory is never paged out from under the game here.
PS4_ABI s32 sceKernelMlock(const void*, u64) {
    return 0;
}

// PS4 sceKernelQueryMemoryProtection(address, out start, out end, out protection).
PS4_ABI s32 sceKernelQueryMemoryProtection(u64 address, u64* start, u64* end, u32* prot) {
    Mapping mapping;
    if (!Find(address, &mapping) || mapping.reserved_only) {
        return Sync::Sce(kEACCES);
    }
    if (start != nullptr) {
        *start = mapping.address;
    }
    if (end != nullptr) {
        *end = mapping.address + mapping.size;
    }
    if (prot != nullptr) {
        *prot = mapping.prot;
    }
    return 0;
}

// PS4 sceKernelGetPrtAperture(index, out address, out size): the three "partially resident
// texture" windows. None is set up here.
PS4_ABI s32 sceKernelGetPrtAperture(s32 index, u64* address, u64* size) {
    if (index < 0 || index >= 3 || address == nullptr || size == nullptr) {
        return Sync::Sce(kEINVAL);
    }
    *address = 0;
    *size = 0;
    return 0;
}

HLE_FUNCTION("libkernel", "getpagesize", GetPageSize);
HLE_FUNCTION("libkernel", "mmap", Mmap);
HLE_FUNCTION("libkernel", "msync", Msync);
HLE_FUNCTION("libkernel", "sceKernelGetDirectMemorySize", sceKernelGetDirectMemorySize);
HLE_FUNCTION("libkernel", "sceKernelAllocateDirectMemory", sceKernelAllocateDirectMemory);
HLE_FUNCTION("libkernel", "sceKernelReleaseDirectMemory", sceKernelReleaseDirectMemory);
HLE_FUNCTION("libkernel", "sceKernelMapDirectMemory", sceKernelMapDirectMemory);
HLE_FUNCTION("libkernel", "sceKernelMapNamedFlexibleMemory", sceKernelMapNamedFlexibleMemory);
HLE_FUNCTION("libkernel", "sceKernelMunmap", sceKernelMunmap);
HLE_FUNCTION("libkernel", "sceKernelMprotect", sceKernelMprotect);
HLE_FUNCTION("libkernel", "sceKernelMlock", sceKernelMlock);
HLE_FUNCTION("libkernel", "sceKernelQueryMemoryProtection", sceKernelQueryMemoryProtection);
HLE_FUNCTION("libkernel", "sceKernelGetPrtAperture", sceKernelGetPrtAperture);

} // namespace

bool Find(u64 address, Mapping* out) {
    State& state = GetState();
    Sync::Guard guard(state.lock);
    auto it = state.mappings.upper_bound(address);
    if (it == state.mappings.begin()) {
        return false;
    }
    --it;
    if (address >= it->second.address + it->second.size) {
        return false;
    }
    if (out != nullptr) {
        *out = it->second;
    }
    return true;
}

bool Readable(u64 address, u64 size) {
    struct Known {
        u64 start = 0, end = 0, changes = 0;
    };
    thread_local Known known[4];
    thread_local u32 next = 0;
    const u64 end = address + size;
    if (end < address) {
        return false;
    }
    // Read before the lookup: a change made during it leaves the range remembered here already
    // out of date, so it is looked up again next time.
    const u64 changes = g_mapping_changes.load(std::memory_order_acquire);
    for (const Known& k : known) {
        if (k.changes == changes && address >= k.start && end <= k.end) {
            return true;
        }
    }
    Mapping mapping;
    if (!Find(address, &mapping) || mapping.reserved_only || end > mapping.address + mapping.size) {
        return false;
    }
    known[next++ & 3] = Known{mapping.address, mapping.address + mapping.size, changes};
    return true;
}

u64 Changes() { return g_mapping_changes.load(std::memory_order_acquire); }

bool Restore(const Mapping& mapping) {
    u64 address = mapping.address;
    const u32 flags = kMapFixed | (mapping.reserved_only ? kMapVoid : 0);
    return Map(&address, mapping.size, mapping.prot, flags, kPage, kNotDirect, mapping.memory_type, mapping.name) == 0 &&
           address == mapping.address;
}

void Remove(u64 address, u64 size) { (void)Unmap(address, size); }

void Reprotect(u64 address, u64 size, u32 prot) { (void)sceKernelMprotect(address, size, static_cast<s32>(prot)); }

std::vector<Mapping> All() {
    State& state = GetState();
    Sync::Guard guard(state.lock);
    std::vector<Mapping> list;
    list.reserve(state.mappings.size());
    for (const auto& [address, mapping] : state.mappings) {
        list.push_back(mapping);
    }
    return list;
}

void LogReport() {
    for (const Mapping& m : All()) {
        LOG_INFO(kLog, "  %#llx..%#llx %8llu KiB prot %#04x %s \"%s\"", m.address,
                 m.address + m.size, m.size >> 10, m.prot,
                 m.reserved_only ? "range" : (m.direct_offset != kNotDirect ? "direct" : "flex  "),
                 m.name);
    }
}

} // namespace Kernel::Memory
