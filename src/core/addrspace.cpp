// SPDX-License-Identifier: GPL-3.0-or-later
// The game's address space on Windows. The map of the three areas is in core/addrspace.h.
//
// Windows hands out address space in 64 KiB units and gives a reservation back only as a whole,
// which does not fit a PS4 program that maps and unmaps 16 KiB pages wherever it likes. So the
// three areas are taken once, as three large Windows reservations that live as long as the
// process, and everything inside them is managed here:
//
//   - a "reserved" range is an entry of our own table (RangeSet), not a Windows object;
//   - memory appears with MEM_COMMIT and disappears with MEM_DECOMMIT, which both work on any
//     4 KiB page of a reservation, so the 64 KiB granularity never shows.
//
// A fixed request outside the three areas gets Windows reservations of its own, rounded out to
// 64 KiB ("host blocks"). A block is given back when the last range inside it is released.
//
// One mutex guards all of it. Nothing here calls back into other parts of the program.
#include "core/addrspace.h"

#include <algorithm>
#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <iterator>
#include <map>
#include <mutex>
#include <utility>
#include <vector>

#include <windows.h>
#define PSAPI_VERSION 2 // GetMappedFileNameW from kernel32, no psapi.lib needed
#include <psapi.h>

#include "base/log.h"

namespace AddrSpace {
namespace {

constexpr u64 kHostPage = 0x1000;         // Windows page: the unit of commit and protection
constexpr u64 kHostGranularity = 0x10000; // Windows reserves address space in these units
constexpr u64 kUserSpaceEnd = 1ull << 47; // no user address at or above this on Windows x64
constexpr u64 kDefaultCommitLimit = 12_GB;

using Range = std::pair<u64, u64>; // [first, second)

// A set of addresses kept as sorted [start, end) ranges that never overlap or touch.
class RangeSet {
public:
    // Adds [start, end). Returns how many bytes were not in the set before.
    u64 Add(u64 start, u64 end) {
        if (start >= end) {
            return 0;
        }
        u64 added = end - start;
        auto it = ranges_.upper_bound(start);
        if (it != ranges_.begin() && std::prev(it)->second >= start) {
            --it; // the range before overlaps or touches the new one
        }
        u64 new_start = start, new_end = end;
        while (it != ranges_.end() && it->first <= end) {
            const u64 common_start = std::max(it->first, start);
            const u64 common_end = std::min(it->second, end);
            if (common_end > common_start) {
                added -= common_end - common_start;
            }
            new_start = std::min(new_start, it->first);
            new_end = std::max(new_end, it->second);
            it = ranges_.erase(it);
        }
        ranges_.emplace_hint(it, new_start, new_end);
        total_ += added;
        return added;
    }

    // Removes [start, end). Returns how many bytes were in the set.
    u64 Remove(u64 start, u64 end) {
        if (start >= end) {
            return 0;
        }
        u64 removed = 0;
        auto it = ranges_.upper_bound(start);
        if (it != ranges_.begin() && std::prev(it)->second > start) {
            --it;
        }
        while (it != ranges_.end() && it->first < end) {
            const u64 old_start = it->first, old_end = it->second;
            const u64 cut_start = std::max(old_start, start);
            const u64 cut_end = std::min(old_end, end);
            it = ranges_.erase(it);
            if (old_start < cut_start) {
                ranges_.emplace_hint(it, old_start, cut_start);
            }
            if (cut_end < old_end) {
                ranges_.emplace_hint(it, cut_end, old_end); // starts at `end`: the loop stops
            }
            removed += cut_end - cut_start;
        }
        total_ -= removed;
        return removed;
    }

    // The whole of [start, end) is in the set.
    bool Covers(u64 start, u64 end) const {
        if (start >= end) {
            return false;
        }
        auto it = ranges_.upper_bound(start);
        return it != ranges_.begin() && std::prev(it)->second >= end;
    }

    // Some byte of [start, end) is in the set.
    bool Overlaps(u64 start, u64 end) const {
        if (start >= end) {
            return false;
        }
        auto it = ranges_.upper_bound(start);
        if (it != ranges_.begin() && std::prev(it)->second > start) {
            return true;
        }
        return it != ranges_.end() && it->first < end;
    }

    // The parts of [start, end) that are not in the set, in address order.
    std::vector<Range> Gaps(u64 start, u64 end) const {
        std::vector<Range> gaps;
        u64 at = start;
        auto it = ranges_.upper_bound(start);
        if (it != ranges_.begin() && std::prev(it)->second > start) {
            --it;
        }
        for (; it != ranges_.end() && it->first < end && at < end; ++it) {
            if (it->first > at) {
                gaps.emplace_back(at, it->first);
            }
            at = std::max(at, it->second);
        }
        if (at < end) {
            gaps.emplace_back(at, end);
        }
        return gaps;
    }

    // Lowest address >= from, a multiple of `align`, where `size` bytes are outside the set and
    // end at or below `limit`. 0 when there is none.
    u64 FindFree(u64 from, u64 limit, u64 size, u64 align) const {
        u64 addr = AlignUp(from, align);
        for (;;) {
            if (addr < from || addr > limit || limit - addr < size) {
                return 0;
            }
            auto it = ranges_.upper_bound(addr);
            if (it != ranges_.begin() && std::prev(it)->second > addr) {
                addr = AlignUp(std::prev(it)->second, align); // inside a range: jump past it
                continue;
            }
            if (it == ranges_.end() || it->first - addr >= size) {
                return addr;
            }
            addr = AlignUp(it->second, align); // the gap is too small: try after the next range
        }
    }

    u64 Total() const {
        return total_;
    }

private:
    std::map<u64, u64> ranges_; // start -> end
    u64 total_ = 0;
};

struct Area {
    const char* name;
    u64 base;
    u64 size;
    constexpr u64 End() const {
        return base + size;
    }
};
constexpr Area kAreas[] = {
    {"image", kImageBase, kImageSize},
    {"runtime", kRuntimeBase, kRuntimeSize},
    {"arena", kArenaBase, kArenaSize},
};
constexpr const Area& kArena = kAreas[2];

const Area* AreaOf(u64 addr) {
    for (const Area& area : kAreas) {
        if (addr >= area.base && addr < area.End()) {
            return &area;
        }
    }
    return nullptr;
}

struct State {
    std::mutex mutex;
    bool ready = false;
    RangeSet reserved;                 // ranges handed out by Reserve / ReserveRuntime (16 KiB units)
    RangeSet committed;                // pages that hold memory (4 KiB units)
    std::map<u64, u64> host_blocks;    // Windows reservations outside the areas: base -> end
    u64 runtime_next = kRuntimeBase;   // bump pointer of ReserveRuntime
    u64 commit_limit = kDefaultCommitLimit;
    bool tracks_writes = false;        // the arena was reserved with Windows' write watch
};

State& GetState() {
    static State state; // built on first use: safe to call from static initialisers
    return state;
}

std::string Format(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
std::string Format(const char* fmt, ...) {
    char buffer[768];
    va_list args;
    va_start(args, fmt);
    std::vsnprintf(buffer, sizeof(buffer), fmt, args);
    va_end(args);
    return buffer;
}

std::string Narrow(const wchar_t* text) {
    char buffer[600];
    const int n = WideCharToMultiByte(CP_UTF8, 0, text, -1, buffer, sizeof(buffer), nullptr, nullptr);
    return n > 0 ? std::string(buffer) : std::string("?");
}

DWORD ToWindows(u32 prot) {
    const bool write = (prot & kWrite) != 0;
    if (prot & kExec) {
        // The PS4 has no execute-only pages either: code is always readable.
        return write ? PAGE_EXECUTE_READWRITE : PAGE_EXECUTE_READ;
    }
    if (write) {
        return PAGE_READWRITE;
    }
    return (prot & kRead) ? PAGE_READONLY : PAGE_NOACCESS;
}

// One line about a region Windows reports: where, what kind, and the file behind it if any.
std::string DescribeRegion(const MEMORY_BASIC_INFORMATION& mbi) {
    const u64 base = reinterpret_cast<u64>(mbi.BaseAddress);
    const char* state = mbi.State == MEM_COMMIT ? "committed" : "reserved";
    const char* type = mbi.Type == MEM_IMAGE    ? "program image"
                       : mbi.Type == MEM_MAPPED ? "mapped view"
                                                : "private memory";
    std::string line = Format("0x%llx +0x%llx %s %s (allocation base 0x%llx)", base,
                              static_cast<u64>(mbi.RegionSize), state, type,
                              reinterpret_cast<u64>(mbi.AllocationBase));
    wchar_t path[512];
    path[0] = 0;
    if (mbi.Type == MEM_IMAGE) {
        GetModuleFileNameW(reinterpret_cast<HMODULE>(mbi.AllocationBase), path, 512);
    } else if (mbi.Type == MEM_MAPPED) {
        GetMappedFileNameW(GetCurrentProcess(), mbi.BaseAddress, path, 512);
    }
    path[511] = 0;
    if (path[0] != 0) {
        line += " " + Narrow(path);
    }
    return line;
}

// What already sits in [begin, end) of this process, for the message of a failed reservation.
std::string DescribeOccupants(u64 begin, u64 end) {
    constexpr int kMaxShown = 6;
    std::string out;
    int shown = 0, hidden = 0;
    u64 busy = 0;
    u64 at = begin;
    while (at < end) {
        MEMORY_BASIC_INFORMATION mbi{};
        if (VirtualQuery(reinterpret_cast<void*>(at), &mbi, sizeof(mbi)) == 0) {
            break;
        }
        const u64 region_start = reinterpret_cast<u64>(mbi.BaseAddress);
        const u64 region_end = region_start + mbi.RegionSize;
        if (mbi.State != MEM_FREE) {
            busy += std::min(region_end, end) - std::max(region_start, begin);
            if (shown < kMaxShown) {
                out += (shown ? "; " : "") + DescribeRegion(mbi);
                ++shown;
            } else {
                ++hidden;
            }
        }
        if (region_end <= at) {
            break;
        }
        at = region_end;
    }
    if (shown == 0) {
        return "Nothing is allocated in that range: Windows refused the request itself.";
    }
    std::string text = Format("Occupied: 0x%llx bytes in %d region(s): ", busy, shown + hidden);
    text += out;
    if (hidden) {
        text += Format("; and %d more", hidden);
    }
    text += ".";
    return text;
}

// Rounds [addr, addr + size) out to Windows pages. False when the range is empty or wraps.
bool HostPageRange(u64 addr, u64 size, u64* start, u64* end) {
    if (size == 0 || addr + size < addr || addr + size > kUserSpaceEnd) {
        return false;
    }
    *start = AlignDown(addr, kHostPage);
    *end = AlignUp(addr + size, kHostPage);
    return true;
}

// Calls fn(piece_start, piece_end) for every part of [start, end) that lies in one Windows
// reservation, because VirtualAlloc / VirtualProtect / VirtualFree refuse a range that crosses
// from one reservation into the next. Inside an area that is the whole range. Stops and returns
// false when fn does.
template <typename Fn>
bool ForEachHostPiece(State& s, u64 start, u64 end, Fn&& fn) {
    if (const Area* area = AreaOf(start); area && end <= area->End()) {
        return fn(start, end);
    }
    auto it = s.host_blocks.upper_bound(start);
    if (it != s.host_blocks.begin() && std::prev(it)->second > start) {
        --it;
    }
    for (; it != s.host_blocks.end() && it->first < end; ++it) {
        const u64 piece_start = std::max(start, it->first);
        const u64 piece_end = std::min(end, it->second);
        if (piece_start < piece_end && !fn(piece_start, piece_end)) {
            return false;
        }
    }
    return true;
}

// Makes every 64 KiB unit touched by [start, end) part of a Windows reservation of ours.
bool AcquireHostBlocks(State& s, u64 start, u64 end) {
    const u64 low = AlignDown(start, kHostGranularity);
    const u64 high = AlignUp(end, kHostGranularity);
    std::vector<Range> made;
    auto it = s.host_blocks.upper_bound(low);
    if (it != s.host_blocks.begin() && std::prev(it)->second > low) {
        --it;
    }
    u64 at = low;
    while (at < high) {
        u64 gap_end = high;
        if (it != s.host_blocks.end() && it->first < high) {
            if (it->first <= at) { // already ours
                at = it->second;
                ++it;
                continue;
            }
            gap_end = it->first;
        }
        void* wanted = reinterpret_cast<void*>(at);
        void* got = VirtualAlloc(wanted, gap_end - at, MEM_RESERVE, PAGE_NOACCESS);
        if (got != wanted) {
            const DWORD code = GetLastError();
            if (got != nullptr) {
                VirtualFree(got, 0, MEM_RELEASE);
            }
            LOG_WARN("addrspace", "cannot reserve 0x%llx..0x%llx outside the guest areas: Windows error %lu. %s",
                     at, gap_end, code, DescribeOccupants(at, gap_end).c_str());
            for (const Range& block : made) {
                VirtualFree(reinterpret_cast<void*>(block.first), 0, MEM_RELEASE);
                s.host_blocks.erase(block.first);
            }
            return false;
        }
        made.emplace_back(at, gap_end);
        s.host_blocks.emplace(at, gap_end);
        at = gap_end;
    }
    return true;
}

// Gives back the Windows reservations around [start, end) that no reserved range uses any more.
void ReleaseUnusedHostBlocks(State& s, u64 start, u64 end) {
    const u64 low = AlignDown(start, kHostGranularity);
    const u64 high = AlignUp(end, kHostGranularity);
    auto it = s.host_blocks.upper_bound(low);
    if (it != s.host_blocks.begin() && std::prev(it)->second > low) {
        --it;
    }
    while (it != s.host_blocks.end() && it->first < high) {
        if (s.reserved.Overlaps(it->first, it->second)) {
            ++it;
            continue;
        }
        if (!VirtualFree(reinterpret_cast<void*>(it->first), 0, MEM_RELEASE)) {
            LOG_ERROR("addrspace", "VirtualFree(release 0x%llx) failed: Windows error %lu", it->first,
                      GetLastError());
        }
        it = s.host_blocks.erase(it);
    }
}

u64 ReserveFixed(State& s, u64 addr, u64 size) {
    if (addr == 0 || addr % kPageSize != 0) {
        LOG_WARN("addrspace", "fixed reservation at 0x%llx refused: not a multiple of 0x%llx", addr, kPageSize);
        return 0;
    }
    const u64 end = addr + size;
    // Windows keeps the first 64 KiB for itself (and would read a null address as "anywhere").
    if (addr < kHostGranularity || end < addr || end > kUserSpaceEnd) {
        LOG_WARN("addrspace", "fixed reservation 0x%llx +0x%llx refused: outside the usable address space", addr,
                 size);
        return 0;
    }
    if (s.reserved.Overlaps(addr, end)) {
        // An ordinary outcome for callers that probe ("map here unless something is there").
        LOG_DEBUG("addrspace", "fixed reservation 0x%llx +0x%llx refused: part of it is reserved", addr, size);
        return 0;
    }
    if (const Area* area = AreaOf(addr)) {
        if (end > area->End()) {
            LOG_WARN("addrspace", "fixed reservation 0x%llx +0x%llx refused: runs past the end of the %s area",
                     addr, size, area->name);
            return 0;
        }
    } else {
        for (const Area& area : kAreas) {
            if (addr < area.End() && end > area.base) {
                LOG_WARN("addrspace", "fixed reservation 0x%llx +0x%llx refused: runs into the %s area", addr,
                         size, area.name);
                return 0;
            }
        }
        if (!AcquireHostBlocks(s, addr, end)) {
            return 0;
        }
    }
    s.reserved.Add(addr, end);
    return addr;
}

} // namespace

bool Init(std::string* error) {
    State& s = GetState();
    std::lock_guard guard(s.mutex);
    if (s.ready) {
        return true;
    }
    for (size_t i = 0; i < std::size(kAreas); ++i) {
        const Area& area = kAreas[i];
        void* wanted = reinterpret_cast<void*>(area.base);
        void* got = nullptr;
        if (&area == &kArena) { // with the notes of written pages, if Windows gives them
            got = VirtualAlloc(wanted, area.size, MEM_RESERVE | MEM_WRITE_WATCH, PAGE_NOACCESS);
            s.tracks_writes = got == wanted;
            if (got != nullptr && got != wanted) {
                VirtualFree(got, 0, MEM_RELEASE);
                got = nullptr;
            }
        }
        if (got == nullptr) {
            got = VirtualAlloc(wanted, area.size, MEM_RESERVE, PAGE_NOACCESS);
        }
        if (got == wanted) {
            continue;
        }
        const DWORD code = GetLastError();
        if (got != nullptr) {
            VirtualFree(got, 0, MEM_RELEASE);
        }
        std::string text =
            Format("cannot reserve the %s area, 0x%llx..0x%llx (%llu MiB of address space): Windows error %lu. ",
                   area.name, area.base, area.End(), area.size >> 20, code);
        text += DescribeOccupants(area.base, area.End());
        text += " AddrSpace::Init has to run before anything else allocates, and the program has to be linked"
                " with /HIGHENTROPYVA:NO so Windows keeps its own memory out of these ranges.";
        for (size_t j = 0; j < i; ++j) {
            VirtualFree(reinterpret_cast<void*>(kAreas[j].base), 0, MEM_RELEASE);
        }
        LOG_ERROR("addrspace", "%s", text.c_str());
        if (error) {
            *error = text;
        }
        return false;
    }
    s.ready = true;
    LOG_INFO("addrspace", "reserved image 0x%llx +%llu MiB, runtime 0x%llx +%llu MiB, arena 0x%llx +%llu GiB",
             kImageBase, kImageSize >> 20, kRuntimeBase, kRuntimeSize >> 20, kArenaBase, kArenaSize >> 30);
    return true;
}

u64 Reserve(u64 hint, u64 size, u64 align, bool fixed) {
    State& s = GetState();
    std::lock_guard guard(s.mutex);
    if (!s.ready) {
        LOG_ERROR("addrspace", "Reserve called before Init");
        return 0;
    }
    if (align < kPageSize) {
        align = kPageSize;
    }
    if (size == 0 || size > kArenaSize || (align & (align - 1)) != 0 || align > kArenaSize) {
        LOG_WARN("addrspace", "Reserve(hint 0x%llx, size 0x%llx, align 0x%llx) refused: bad size or alignment",
                 hint, size, align);
        return 0;
    }
    size = AlignUp(size, kPageSize);
    if (fixed) {
        return ReserveFixed(s, hint, size);
    }

    u64 addr = 0;
    if (hint != 0) {
        // At the hint if that is free, else the lowest free range above it in the same area.
        if (const Area* area = AreaOf(hint)) {
            addr = s.reserved.FindFree(hint, area->End(), size, align);
        }
    }
    if (addr == 0) {
        // No hint, a hint outside the areas, or nothing free above it: anywhere in the arena.
        addr = s.reserved.FindFree(kArena.base, kArena.End(), size, align);
    }
    if (addr == 0) {
        LOG_WARN("addrspace", "Reserve(hint 0x%llx, size 0x%llx, align 0x%llx): no free range left", hint, size,
                 align);
        return 0;
    }
    s.reserved.Add(addr, addr + size);
    return addr;
}

u64 ReserveRuntime(u64 size, u64 align) {
    State& s = GetState();
    std::lock_guard guard(s.mutex);
    if (!s.ready) {
        LOG_ERROR("addrspace", "ReserveRuntime called before Init");
        return 0;
    }
    if (align < kPageSize) {
        align = kPageSize;
    }
    if (size == 0 || size > kRuntimeSize || (align & (align - 1)) != 0 || align > kRuntimeSize) {
        LOG_WARN("addrspace", "ReserveRuntime(size 0x%llx, align 0x%llx) refused: bad size or alignment", size,
                 align);
        return 0;
    }
    size = AlignUp(size, kPageSize);
    // The pointer only moves up. FindFree also steps over ranges somebody reserved at a fixed
    // address inside the runtime area.
    const u64 addr = s.reserved.FindFree(s.runtime_next, kRuntimeBase + kRuntimeSize, size, align);
    if (addr == 0) {
        LOG_ERROR("addrspace", "ReserveRuntime(size 0x%llx, align 0x%llx): the runtime area is full", size, align);
        return 0;
    }
    s.reserved.Add(addr, addr + size);
    s.runtime_next = addr + size;
    return addr;
}

bool Commit(u64 addr, u64 size, u32 prot) {
    State& s = GetState();
    std::lock_guard guard(s.mutex);
    u64 start = 0, end = 0;
    if (!HostPageRange(addr, size, &start, &end) || !s.reserved.Covers(start, end)) {
        LOG_WARN("addrspace", "Commit(0x%llx +0x%llx) refused: the range is not reserved", addr, size);
        return false;
    }
    // Pages that already hold memory keep their contents and are not counted twice.
    const std::vector<Range> gaps = s.committed.Gaps(start, end);
    u64 fresh = 0;
    for (const Range& gap : gaps) {
        fresh += gap.second - gap.first;
    }
    if (s.committed.Total() + fresh > s.commit_limit) {
        LOG_ERROR("addrspace",
                  "Commit(0x%llx +0x%llx) refused: %llu MiB are committed and the limit is %llu MiB "
                  "(AddrSpace::SetCommitLimit)",
                  addr, size, s.committed.Total() >> 20, s.commit_limit >> 20);
        return false;
    }
    if (fresh != end - start) {
        LOG_DEBUG("addrspace", "Commit(0x%llx +0x%llx): 0x%llx bytes were committed already and keep their contents",
                  addr, size, end - start - fresh);
    }
    const DWORD protection = ToWindows(prot);
    DWORD code = 0;
    u64 done_end = start;
    const bool ok = ForEachHostPiece(s, start, end, [&](u64 piece_start, u64 piece_end) {
        if (!VirtualAlloc(reinterpret_cast<void*>(piece_start), piece_end - piece_start, MEM_COMMIT, protection)) {
            code = GetLastError();
            return false;
        }
        done_end = piece_end;
        return true;
    });
    if (!ok) {
        // Give back what this call had committed before the failure.
        for (const Range& gap : gaps) {
            const u64 undo_end = std::min(gap.second, done_end);
            if (gap.first < undo_end) {
                ForEachHostPiece(s, gap.first, undo_end, [](u64 piece_start, u64 piece_end) {
                    VirtualFree(reinterpret_cast<void*>(piece_start), piece_end - piece_start, MEM_DECOMMIT);
                    return true;
                });
            }
        }
        LOG_ERROR("addrspace", "Commit(0x%llx +0x%llx) failed: Windows error %lu%s", addr, size, code,
                  code == ERROR_COMMITMENT_LIMIT || code == ERROR_NOT_ENOUGH_MEMORY
                      ? " (the machine is out of memory plus page file)"
                      : "");
        return false;
    }
    s.committed.Add(start, end);
    return true;
}

bool Protect(u64 addr, u64 size, u32 prot) {
    State& s = GetState();
    std::lock_guard guard(s.mutex);
    u64 start = 0, end = 0;
    if (!HostPageRange(addr, size, &start, &end) || !s.committed.Covers(start, end)) {
        LOG_WARN("addrspace", "Protect(0x%llx +0x%llx) refused: not all of the range is committed", addr, size);
        return false;
    }
    const DWORD protection = ToWindows(prot);
    DWORD code = 0;
    const bool ok = ForEachHostPiece(s, start, end, [&](u64 piece_start, u64 piece_end) {
        DWORD old = 0;
        if (!VirtualProtect(reinterpret_cast<void*>(piece_start), piece_end - piece_start, protection, &old)) {
            code = GetLastError();
            return false;
        }
        return true;
    });
    if (!ok) {
        LOG_ERROR("addrspace", "Protect(0x%llx +0x%llx, prot %u) failed: Windows error %lu", addr, size, prot, code);
    }
    return ok;
}

bool Decommit(u64 addr, u64 size) {
    State& s = GetState();
    std::lock_guard guard(s.mutex);
    u64 start = 0, end = 0;
    if (!HostPageRange(addr, size, &start, &end) || !s.reserved.Covers(start, end)) {
        LOG_WARN("addrspace", "Decommit(0x%llx +0x%llx) refused: the range is not reserved", addr, size);
        return false;
    }
    DWORD code = 0;
    const bool ok = ForEachHostPiece(s, start, end, [&](u64 piece_start, u64 piece_end) {
        // Windows accepts pages that hold no memory in a decommit.
        if (!VirtualFree(reinterpret_cast<void*>(piece_start), piece_end - piece_start, MEM_DECOMMIT)) {
            code = GetLastError();
            return false;
        }
        s.committed.Remove(piece_start, piece_end);
        return true;
    });
    if (!ok) {
        LOG_ERROR("addrspace", "Decommit(0x%llx +0x%llx) failed: Windows error %lu", addr, size, code);
    }
    return ok;
}

bool Release(u64 addr, u64 size) {
    State& s = GetState();
    std::lock_guard guard(s.mutex);
    const u64 end = AlignUp(addr + size, kPageSize); // Reserve rounded the size up the same way
    if (size == 0 || addr % kPageSize != 0 || end <= addr || !s.reserved.Covers(addr, end)) {
        LOG_WARN("addrspace", "Release(0x%llx +0x%llx) refused: the range is not reserved", addr, size);
        return false;
    }
    DWORD code = 0;
    const bool ok = ForEachHostPiece(s, addr, end, [&](u64 piece_start, u64 piece_end) {
        if (!VirtualFree(reinterpret_cast<void*>(piece_start), piece_end - piece_start, MEM_DECOMMIT)) {
            code = GetLastError();
            return false;
        }
        s.committed.Remove(piece_start, piece_end);
        return true;
    });
    if (!ok) {
        LOG_ERROR("addrspace", "Release(0x%llx +0x%llx): decommit failed, Windows error %lu; the range stays reserved",
                  addr, size, code);
        return false;
    }
    s.reserved.Remove(addr, end);
    if (AreaOf(addr) == nullptr) {
        ReleaseUnusedHostBlocks(s, addr, end);
    }
    return true;
}

bool IsReserved(u64 addr, u64 size) {
    State& s = GetState();
    std::lock_guard guard(s.mutex);
    const u64 end = addr + (size ? size : 1);
    return end > addr && s.reserved.Covers(addr, end);
}

bool TracksWrites() { return GetState().tracks_writes; }

namespace {
std::atomic<TakenHook> g_taken_hook{nullptr};
} // namespace

void SetTakenHook(TakenHook hook) { g_taken_hook.store(hook, std::memory_order_release); }

size_t TakeWrittenPages(u64 start, u64 size, u64* pages, size_t capacity, bool* success) {
    if (success != nullptr) {
        *success = false;
    }
    if (!GetState().tracks_writes || capacity == 0) {
        return 0;
    }
    static_assert(sizeof(void*) == sizeof(u64));
    // Windows makes the whole answer list ready on every call, so a list longer than the range
    // has pages costs time for nothing: with 65536 places a question about 2 MiB took ~5 us, with
    // 512 places ~1.2 us (measured on Windows 11, 15/11/2026).
    const u64 range_pages = (start + size + 0xFFF) / 0x1000 - start / 0x1000;
    ULONG_PTR count = static_cast<ULONG_PTR>(std::min<u64>(capacity, range_pages));
    DWORD granularity = 0;
    if (GetWriteWatch(WRITE_WATCH_FLAG_RESET, reinterpret_cast<void*>(start), size,
                      reinterpret_cast<void**>(pages), &count, &granularity) != 0) {
        return 0;
    }
    if (success != nullptr) {
        *success = true;
    }
    if (const TakenHook hook = g_taken_hook.load(std::memory_order_acquire); hook != nullptr && count != 0) {
        hook(pages, count);
    }
    return count;
}

size_t PeekWrittenPages(u64 start, u64 size, u64* pages, size_t capacity) {
    if (!GetState().tracks_writes || capacity == 0) {
        return 0;
    }
    const u64 range_pages = (start + size + 0xFFF) / 0x1000 - start / 0x1000;
    ULONG_PTR count = static_cast<ULONG_PTR>(std::min<u64>(capacity, range_pages));
    DWORD granularity = 0;
    if (GetWriteWatch(0, reinterpret_cast<void*>(start), size, reinterpret_cast<void**>(pages), &count,
                      &granularity) != 0) {
        return 0;
    }
    return count;
}

size_t CountWrittenPages(u64 start, u64 size, bool* success) {
    void* pages[64];
    ULONG_PTR count = std::size(pages);
    DWORD granularity = 0;
    const bool ok = GetState().tracks_writes &&
                    GetWriteWatch(0, reinterpret_cast<void*>(start), size, pages, &count, &granularity) == 0;
    if (success != nullptr) {
        *success = ok;
    }
    return ok ? count : 0;
}

void ForgetWrittenPages(u64 start, u64 size) {
    if (!GetState().tracks_writes) {
        return;
    }
    if (g_taken_hook.load(std::memory_order_acquire) != nullptr) {
        // The replay's recorder: the pages forgotten count as taken. Taken (each reset as it is
        // reported) rather than looked at and reset after, so a write in between is not lost to
        // it (twelfth review, R3). TakeWrittenPages tells the hook.
        std::vector<u64> pages(1u << 16);
        for (u64 at = start; at < start + size;) {
            const size_t count = TakeWrittenPages(at, start + size - at, pages.data(), pages.size());
            if (count < pages.size()) {
                break;
            }
            at = pages[count - 1] + 0x1000;
        }
        return;
    }
    ResetWriteWatch(reinterpret_cast<void*>(start), size);
}

void SetCommitLimit(u64 bytes) {
    State& s = GetState();
    std::lock_guard guard(s.mutex);
    s.commit_limit = bytes;
    if (s.committed.Total() > bytes) {
        LOG_WARN("addrspace", "commit limit set to %llu MiB while %llu MiB are committed: every further Commit fails",
                 bytes >> 20, s.committed.Total() >> 20);
    }
}

Stats GetStats() {
    State& s = GetState();
    std::lock_guard guard(s.mutex);
    return Stats{s.reserved.Total(), s.committed.Total(), s.commit_limit};
}

} // namespace AddrSpace
