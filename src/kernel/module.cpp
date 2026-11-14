// SPDX-License-Identifier: GPL-3.0-or-later
//
// libkernel: what the game's C library asks the system about the loaded program files.
//
//     sceKernelGetProcParam                         the executable's process parameter block
//     _sceKernelRtldSetApplicationHeapAPI           the C library hands its heap functions to the
//                                                   dynamic linker
//     sceKernelGetModuleInfoFromAddr                description of the module holding an address
//     sceKernelGetModuleInfoForUnwind               where that module's exception tables are
//     __elf_phdr_match_addr                         is an address inside the module's code?
//     sceKernelInternalMemoryGetModuleSegmentInfo   see the function
//
// Everything is answered from core/modules.h (filled by the linker). How the game's libc.prx (1.07)
// uses each function was read from its code and is noted at the function.

#include <cstring>

#include "base/log.h"
#include "base/types.h"
#include "core/addrspace.h"
#include "core/modules.h"
#include "core/tls.h"
#include "hle/hle.h"
#include "kernel/errors.h"

namespace {

using Kernel::SceError;

// The linker stores absolute addresses in Modules::Module. Should a field still hold an address
// relative to the module (they are far below any base), it is made absolute here.
u64 Absolute(const Modules::Module& m, u64 value) {
    if (value == 0)
        return 0;
    return value < m.base ? m.base + value : value;
}

bool InsideModule(const Modules::Module& m, u64 addr, u64 size) {
    return addr >= m.base && size <= m.size && addr - m.base <= m.size - size;
}

// ------------------------------------------------------------------------------------------------
// Process parameters
// ------------------------------------------------------------------------------------------------

// The block the SCE_PROCPARAM program header of the executable points at. `size` says how much of
// it exists: 0x48 in this game (up to and including mem_param). The pointers are relocated by the
// linker like any other data.
struct ProcParam {
    u64 size;
    u32 magic; // "ORBI"
    u32 entry_count;
    u64 sdk_version;
    const char* process_name;
    const char* main_thread_name;
    const u32* main_thread_priority;
    const u32* main_thread_stack_size;
    const void* libc_param; // read by the game's C library (heap sizes, replacement functions)
    const void* mem_param;  // kernel memory parameters
    const void* fs_param;
    const u32* process_preload_enabled;
    u64 reserved;
};
static_assert(sizeof(ProcParam) == 0x60);
static_assert(offsetof(ProcParam, sdk_version) == 0x10);
static_assert(offsetof(ProcParam, libc_param) == 0x38);
static_assert(offsetof(ProcParam, mem_param) == 0x40);

constexpr u32 kProcParamMagic = 0x4942524F; // 'O' 'R' 'B' 'I'

// void* sceKernelGetProcParam(void)
// Returns the address of the executable's process parameter block, or null when it has none.
// The game's C library checks the size field and follows libc_param.
PS4_ABI const ProcParam* sceKernelGetProcParam() {
    const Modules::Module* main = Modules::Main();
    if (main == nullptr) {
        LOG_WARN("kernel.module", "sceKernelGetProcParam: no executable is loaded");
        return nullptr;
    }
    u64 addr = Absolute(*main, main->proc_param);
    if (addr == 0)
        addr = Absolute(*main, main->image.proc_param);
    if (addr == 0) {
        LOG_WARN("kernel.module", "sceKernelGetProcParam: %s has no process parameter block", main->name.c_str());
        return nullptr;
    }
    const auto* param = reinterpret_cast<const ProcParam*>(addr);

    static bool described = false;
    if (!described) {
        described = true;
        LOG_INFO("kernel.module", "process parameters at %#llx: size %#llx, magic %#x%s, entries %u, SDK %#llx",
                 static_cast<unsigned long long>(addr), static_cast<unsigned long long>(param->size), param->magic,
                 param->magic == kProcParamMagic ? "" : " (unexpected)", param->entry_count,
                 static_cast<unsigned long long>(param->sdk_version));
        if (param->size >= offsetof(ProcParam, mem_param) + 8) {
            LOG_INFO("kernel.module", "process parameters: libc %p, memory %p", param->libc_param, param->mem_param);
        }
    } else {
        LOG_TRACE("kernel.module", "sceKernelGetProcParam() = %#llx", static_cast<unsigned long long>(addr));
    }
    return param;
}
HLE_FUNCTION("libkernel", "sceKernelGetProcParam", sceKernelGetProcParam);

// ------------------------------------------------------------------------------------------------
// Application heap functions
// ------------------------------------------------------------------------------------------------

// The table the game's C library passes while it initialises its heap, so the PS4's dynamic linker
// can allocate from the application's heap (thread-local blocks of modules loaded later). It lives
// in the C library's data and is read at the time of use, because the C library may still change
// entries. Slots confirmed from libc.prx 1.07: 0 = malloc, 1 = free, 6 = posix_memalign (these are
// the ones a replacement table supplied by the game overrides). Slots 2..5 are other allocation
// functions whose order was not confirmed, so they are only logged.
constexpr u32 kHeapApiSlots = 7;
u64* g_application_heap_api = nullptr;

// void _sceKernelRtldSetApplicationHeapAPI(void* api[])
// Keeps the table. Nothing in this program allocates through it yet: thread-local blocks come
// from Tls. Kernel::ApplicationHeapApi() below is how other code can reach it.
PS4_ABI void _sceKernelRtldSetApplicationHeapAPI(u64* api) {
    g_application_heap_api = api;
    if (api == nullptr) {
        LOG_WARN("kernel.module", "_sceKernelRtldSetApplicationHeapAPI(null): table cleared");
        return;
    }
    LOG_INFO("kernel.module", "application heap functions registered (table at %p): malloc %s, free %s, posix_memalign %s",
             static_cast<void*>(api), Modules::Describe(api[0]).c_str(), Modules::Describe(api[1]).c_str(),
             Modules::Describe(api[6]).c_str());
    for (u32 i = 2; i < kHeapApiSlots - 1; ++i) {
        LOG_DEBUG("kernel.module", "application heap table slot %u: %s", i, Modules::Describe(api[i]).c_str());
    }
}
HLE_FUNCTION("libkernel", "_sceKernelRtldSetApplicationHeapAPI", _sceKernelRtldSetApplicationHeapAPI);

} // namespace

namespace Kernel {

// The table registered by the game's C library (see above), or null before that happened. Not in
// a header yet: declare it where it is needed, or ask for a header.
u64* ApplicationHeapApi() {
    return g_application_heap_api;
}

} // namespace Kernel

namespace {

// ------------------------------------------------------------------------------------------------
// Module descriptions
// ------------------------------------------------------------------------------------------------

constexpr u32 kMaxModuleName = 256;
constexpr u32 kMaxSegments = 4;

// Memory protection as the PS4's kernel reports it.
constexpr s32 kProtRead = 1;
constexpr s32 kProtWrite = 2;
constexpr s32 kProtExec = 4;

struct ModuleSegmentInfo {
    u64 address;
    u32 size;
    s32 prot; // kProt* bits
};
static_assert(sizeof(ModuleSegmentInfo) == 16);

// SceKernelModuleInfoEx, filled by sceKernelGetModuleInfoFromAddr.
struct ModuleInfoEx {
    u64 st_size;
    char name[kMaxModuleName];
    s32 id;
    u32 tls_index;
    u64 tls_init_addr;
    u32 tls_init_size;
    u32 tls_size;
    u32 tls_offset;
    u32 tls_align;
    u64 init_proc_addr;
    u64 fini_proc_addr;
    u64 reserved1;
    u64 reserved2;
    u64 eh_frame_hdr_addr;
    u64 eh_frame_addr;
    u32 eh_frame_hdr_size;
    u32 eh_frame_size;
    ModuleSegmentInfo segments[kMaxSegments];
    u32 segment_count;
    u32 padding;
};
static_assert(sizeof(ModuleInfoEx) == 0x1A8); // the buffer libc.prx reserves on its stack
static_assert(offsetof(ModuleInfoEx, id) == 0x108);
static_assert(offsetof(ModuleInfoEx, init_proc_addr) == 0x128);
static_assert(offsetof(ModuleInfoEx, eh_frame_hdr_addr) == 0x148);
static_assert(offsetof(ModuleInfoEx, segments) == 0x160);
static_assert(offsetof(ModuleInfoEx, segment_count) == 0x1A0);

// SceKernelModuleInfoForUnwind, filled by sceKernelGetModuleInfoForUnwind.
struct ModuleInfoForUnwind {
    u64 st_size; // set by the caller: 0x130
    char name[kMaxModuleName];
    u64 eh_frame_hdr_addr;
    u64 eh_frame_addr;
    u64 eh_frame_size;
    u64 seg0_addr; // the code segment
    u64 seg0_size;
};
static_assert(sizeof(ModuleInfoForUnwind) == 0x130);
static_assert(offsetof(ModuleInfoForUnwind, eh_frame_hdr_addr) == 0x108);
static_assert(offsetof(ModuleInfoForUnwind, eh_frame_addr) == 0x110);
static_assert(offsetof(ModuleInfoForUnwind, eh_frame_size) == 0x118);
static_assert(offsetof(ModuleInfoForUnwind, seg0_addr) == 0x120);
static_assert(offsetof(ModuleInfoForUnwind, seg0_size) == 0x128);

s32 ProtFromSegmentFlags(u32 flags) {
    s32 prot = 0;
    if (flags & Loader::kPfRead)
        prot |= kProtRead;
    if (flags & Loader::kPfWrite)
        prot |= kProtWrite;
    if (flags & Loader::kPfExec)
        prot |= kProtExec;
    return prot;
}

// --- Exception tables -------------------------------------------------------------------------

// A module's GNU_EH_FRAME program header covers ".eh_frame_hdr": a small header with an encoded
// pointer to ".eh_frame" (the call frame records the C++ runtime unwinds with), followed by a
// search table. The PS4 reports both sections.
struct EhFrameLocation {
    u64 hdr_addr = 0;
    u64 hdr_size = 0;
    u64 frame_addr = 0;
    u64 frame_size = 0;
};

// Pointer encodings of the exception tables (DW_EH_PE_*): low four bits = how the value is
// stored, bits 4..6 = what it is relative to, bit 7 = the result is the address of the pointer.
constexpr u8 kEncOmit = 0xFF;

template <typename T>
T Load(u64 addr) {
    T value;
    std::memcpy(&value, reinterpret_cast<const void*>(addr), sizeof(T));
    return value;
}

// Decodes the pointer stored at `addr` (inside `m`) with encoding `enc`; `data_base` is what
// "data relative" refers to (the start of .eh_frame_hdr). False for encodings that cannot occur
// in a header pointer or that are not handled.
bool DecodeEhPointer(const Modules::Module& m, u64 addr, u8 enc, u64 data_base, u64* out) {
    if (enc == kEncOmit)
        return false;
    u64 value;
    switch (enc & 0x0F) {
    case 0x00: // absolute pointer
    case 0x04: // unsigned 8 bytes
    case 0x0C: // signed 8 bytes
        if (!InsideModule(m, addr, 8))
            return false;
        value = Load<u64>(addr);
        break;
    case 0x02: // unsigned 2 bytes
        if (!InsideModule(m, addr, 2))
            return false;
        value = Load<u16>(addr);
        break;
    case 0x03: // unsigned 4 bytes
        if (!InsideModule(m, addr, 4))
            return false;
        value = Load<u32>(addr);
        break;
    case 0x0A: // signed 2 bytes
        if (!InsideModule(m, addr, 2))
            return false;
        value = static_cast<u64>(static_cast<s64>(Load<s16>(addr)));
        break;
    case 0x0B: // signed 4 bytes
        if (!InsideModule(m, addr, 4))
            return false;
        value = static_cast<u64>(static_cast<s64>(Load<s32>(addr)));
        break;
    default: // LEB128 forms are not used for this pointer
        return false;
    }
    switch (enc & 0x70) {
    case 0x00: // absolute
        break;
    case 0x10: // relative to the address of the field itself
        value += addr;
        break;
    case 0x30: // relative to the start of .eh_frame_hdr
        value += data_base;
        break;
    default:
        return false;
    }
    if (enc & 0x80) { // indirect: the value is the address of the pointer
        if (!InsideModule(m, value, 8))
            return false;
        value = Load<u64>(value);
    }
    *out = value;
    return true;
}

// Length of .eh_frame found by walking its records: each starts with a 32-bit length (0xFFFFFFFF
// = a 64-bit length follows); a zero length ends the section and is counted. `limit` is the end
// of the memory that may be read.
u64 MeasureEhFrame(u64 start, u64 limit) {
    u64 p = start;
    while (p + 4 <= limit) {
        const u32 length = Load<u32>(p);
        if (length == 0) {
            p += 4;
            break;
        }
        u64 next;
        if (length == 0xFFFFFFFFu) {
            if (p + 12 > limit)
                break;
            next = p + 12 + Load<u64>(p + 4);
        } else {
            next = p + 4 + length;
        }
        if (next <= p || next > limit)
            break;
        p = next;
    }
    return p - start;
}

EhFrameLocation LocateEhFrame(const Modules::Module& m) {
    EhFrameLocation loc;
    loc.hdr_addr = Absolute(m, m.eh_frame_hdr);
    loc.hdr_size = m.eh_frame_hdr_size;
    if (loc.hdr_addr == 0 && m.image.eh_frame_hdr_size != 0) {
        loc.hdr_addr = m.base + m.image.eh_frame_hdr;
        loc.hdr_size = m.image.eh_frame_hdr_size;
    }
    if (loc.hdr_addr == 0)
        return loc; // the module has no exception tables

    // Header: version (1), encoding of the .eh_frame pointer, two encodings for the search table,
    // then the pointer itself.
    if (!InsideModule(m, loc.hdr_addr, 8) || Load<u8>(loc.hdr_addr) != 1) {
        LOG_WARN("kernel.module", "%s: .eh_frame_hdr at %#llx is outside the module or has an unknown version",
                 m.name.c_str(), static_cast<unsigned long long>(loc.hdr_addr));
        return loc;
    }
    const u8 enc = Load<u8>(loc.hdr_addr + 1);
    u64 frame = 0;
    if (!DecodeEhPointer(m, loc.hdr_addr + 4, enc, loc.hdr_addr, &frame) || !InsideModule(m, frame, 4)) {
        LOG_WARN("kernel.module", "%s: cannot decode the .eh_frame pointer (encoding %#x)", m.name.c_str(), enc);
        return loc;
    }
    loc.frame_addr = frame;

    if (frame < loc.hdr_addr) {
        // The layout of all three files of this game: .eh_frame ends where .eh_frame_hdr begins.
        loc.frame_size = loc.hdr_addr - frame;
    } else {
        // .eh_frame after its header: measure it, inside the segment that holds it.
        u64 limit = m.base + m.size;
        for (const Loader::Segment& s : m.image.segments) {
            const u64 begin = m.base + s.vaddr;
            if (frame >= begin && frame < begin + s.memsz) {
                limit = begin + s.memsz;
                break;
            }
        }
        loc.frame_size = MeasureEhFrame(frame, limit);
    }
    return loc;
}

void CopyName(char (&dst)[kMaxModuleName], const std::string& name) {
    std::memset(dst, 0, sizeof(dst));
    std::memcpy(dst, name.data(), name.size() < kMaxModuleName - 1 ? name.size() : kMaxModuleName - 1);
}

// Size of a segment as mapped: whole PS4 pages.
u64 MappedSize(const Loader::Segment& s) {
    return AlignUp(s.memsz, AddrSpace::kPageSize);
}

void DescribeModule(const Modules::Module& m, ModuleInfoEx* info) {
    std::memset(info, 0, sizeof(*info));
    info->st_size = sizeof(*info);
    CopyName(info->name, m.name);
    info->id = m.handle;

    info->tls_index = m.tls_index;
    if (m.tls_index != 0 && m.image.tls.present) {
        info->tls_init_addr = m.base + m.image.tls.vaddr;
        info->tls_init_size = static_cast<u32>(m.image.tls.filesz);
        info->tls_size = static_cast<u32>(m.image.tls.memsz);
        info->tls_offset = static_cast<u32>(Tls::StaticOffset(m.tls_index));
        info->tls_align = static_cast<u32>(m.image.tls.align);
    }
    info->init_proc_addr = Absolute(m, m.init);
    info->fini_proc_addr = Absolute(m, m.fini);

    const EhFrameLocation eh = LocateEhFrame(m);
    info->eh_frame_hdr_addr = eh.hdr_addr;
    info->eh_frame_addr = eh.frame_addr;
    info->eh_frame_hdr_size = static_cast<u32>(eh.hdr_size);
    info->eh_frame_size = static_cast<u32>(eh.frame_size);

    for (const Loader::Segment& s : m.image.segments) {
        if (info->segment_count == kMaxSegments) {
            LOG_WARN("kernel.module", "%s has more than %u segments; the rest is not reported", m.name.c_str(), kMaxSegments);
            break;
        }
        ModuleSegmentInfo& out = info->segments[info->segment_count++];
        out.address = m.base + s.vaddr;
        out.size = static_cast<u32>(MappedSize(s));
        out.prot = ProtFromSegmentFlags(s.flags);
    }
}

// The PS4 accepts flag values 0, 1 and 2 in both address queries (libc.prx passes 1 for
// unwinding and 2 from __cxa_finalize); they do not change the answer here.
constexpr s32 kMaxQueryFlags = 2;

// int sceKernelGetModuleInfoFromAddr(void* addr, int flags, SceKernelModuleInfoEx* info)
// Describes the module that contains `addr`. The caller's st_size is not checked: libc.prx calls
// this with an uninitialised buffer of 0x1A8 bytes.
PS4_ABI s32 sceKernelGetModuleInfoFromAddr(u64 addr, s32 flags, ModuleInfoEx* info) {
    if (info == nullptr)
        return SceError(Kernel::kEFAULT);
    if (flags < 0 || flags > kMaxQueryFlags) {
        LOG_WARN("kernel.module", "sceKernelGetModuleInfoFromAddr(%#llx): unsupported flags %d",
                 static_cast<unsigned long long>(addr), flags);
        std::memset(info, 0, sizeof(*info));
        return SceError(Kernel::kEINVAL);
    }
    const Modules::Module* m = Modules::ByAddress(addr);
    if (m == nullptr) {
        LOG_DEBUG("kernel.module", "sceKernelGetModuleInfoFromAddr(%#llx): no module at that address",
                  static_cast<unsigned long long>(addr));
        return SceError(Kernel::kESRCH);
    }
    DescribeModule(*m, info);
    LOG_DEBUG("kernel.module", "sceKernelGetModuleInfoFromAddr(%#llx, %d) = %s, %u segments",
              static_cast<unsigned long long>(addr), flags, m->name.c_str(), info->segment_count);
    return Kernel::kOk;
}
HLE_FUNCTION("libkernel", "sceKernelGetModuleInfoFromAddr", sceKernelGetModuleInfoFromAddr);

// int sceKernelGetModuleInfoForUnwind(void* addr, int flags, SceKernelModuleInfoForUnwind* info)
// What the C++ runtime needs to unwind through the module containing `addr`: its exception
// tables and its code segment. libc.prx reads eh_frame_hdr_addr (and the header behind it),
// seg0_addr and seg0_size. Called for every frame of every unwind, so it logs at Trace only.
PS4_ABI s32 sceKernelGetModuleInfoForUnwind(u64 addr, s32 flags, ModuleInfoForUnwind* info) {
    if (info == nullptr)
        return SceError(Kernel::kEFAULT);
    if (flags < 0 || flags > kMaxQueryFlags) {
        LOG_WARN("kernel.module", "sceKernelGetModuleInfoForUnwind(%#llx): unsupported flags %d",
                 static_cast<unsigned long long>(addr), flags);
        return SceError(Kernel::kEINVAL);
    }
    if (info->st_size < sizeof(ModuleInfoForUnwind)) {
        LOG_WARN("kernel.module", "sceKernelGetModuleInfoForUnwind: structure of %#llx bytes, %#zx expected",
                 static_cast<unsigned long long>(info->st_size), sizeof(ModuleInfoForUnwind));
        return SceError(Kernel::kEINVAL);
    }
    const Modules::Module* m = Modules::ByAddress(addr);
    if (m == nullptr) {
        LOG_DEBUG("kernel.module", "sceKernelGetModuleInfoForUnwind(%#llx): no module at that address",
                  static_cast<unsigned long long>(addr));
        return SceError(Kernel::kESRCH);
    }

    const u64 st_size = info->st_size;
    std::memset(info, 0, sizeof(*info));
    info->st_size = st_size;
    CopyName(info->name, m->name);

    const EhFrameLocation eh = LocateEhFrame(*m);
    info->eh_frame_hdr_addr = eh.hdr_addr;
    info->eh_frame_addr = eh.frame_addr;
    info->eh_frame_size = eh.frame_size;
    if (!m->image.segments.empty()) {
        const Loader::Segment& code = m->image.segments.front();
        info->seg0_addr = m->base + code.vaddr;
        info->seg0_size = MappedSize(code);
    } else {
        info->seg0_addr = m->base;
        info->seg0_size = m->size;
    }
    LOG_TRACE("kernel.module", "sceKernelGetModuleInfoForUnwind(%#llx) = %s: eh_frame_hdr %#llx, eh_frame %#llx + %#llx",
              static_cast<unsigned long long>(addr), m->name.c_str(), static_cast<unsigned long long>(eh.hdr_addr),
              static_cast<unsigned long long>(eh.frame_addr), static_cast<unsigned long long>(eh.frame_size));
    return Kernel::kOk;
}
HLE_FUNCTION("libkernel", "sceKernelGetModuleInfoForUnwind", sceKernelGetModuleInfoForUnwind);

// int __elf_phdr_match_addr(SceKernelModuleInfoEx* info, void* addr)
// Non-zero when `addr` lies in an executable segment of the module described by `info`. On
// FreeBSD the first parameter is a dl_phdr_info; on the PS4 the C library passes the structure it
// got from sceKernelGetModuleInfoFromAddr (libc.prx does so in __cxa_finalize, to decide whether
// an exit handler belongs to the module being unloaded).
PS4_ABI s32 ElfPhdrMatchAddr(const ModuleInfoEx* info, u64 addr) {
    if (info == nullptr) {
        LOG_WARN("kernel.module", "__elf_phdr_match_addr: null module description");
        return 0;
    }
    const u32 count = info->segment_count < kMaxSegments ? info->segment_count : kMaxSegments;
    for (u32 i = 0; i < count; ++i) {
        const ModuleSegmentInfo& s = info->segments[i];
        if ((s.prot & kProtExec) != 0 && addr >= s.address && addr - s.address < s.size)
            return 1;
    }
    return 0;
}
HLE_FUNCTION("libkernel", "__elf_phdr_match_addr", ElfPhdrMatchAddr);

// What sceKernelInternalMemoryGetModuleSegmentInfo fills.
struct InternalSegmentRange {
    u64 address;
    u64 size;
};
static_assert(sizeof(InternalSegmentRange) == 16);

// int sceKernelInternalMemoryGetModuleSegmentInfo(range*)
// Not documented anywhere that could be found. libc.prx calls it while it sets up heap tracing,
// with a zeroed 16-byte block, traps if the result is not 0, then keeps the two quadwords and
// treats a zero first quadword as "nothing to track". This implementation always answers that:
// success with both fields zero.
PS4_ABI s32 sceKernelInternalMemoryGetModuleSegmentInfo(InternalSegmentRange* range) {
    static bool noted = false;
    if (!noted) {
        noted = true;
        LOG_INFO("kernel.module", "sceKernelInternalMemoryGetModuleSegmentInfo(%p): reporting no segment (fixed answer)",
                 static_cast<void*>(range));
    }
    if (range == nullptr)
        return SceError(Kernel::kEFAULT);
    range->address = 0;
    range->size = 0;
    return Kernel::kOk;
}
HLE_FUNCTION("libkernel", "sceKernelInternalMemoryGetModuleSegmentInfo", sceKernelInternalMemoryGetModuleSegmentInfo);

} // namespace
