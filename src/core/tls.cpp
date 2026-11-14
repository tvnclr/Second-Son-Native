// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/tls.h"

#include <atomic>
#include <cstdlib>
#include <cstring>
#include <vector>

#include <malloc.h>
#include <windows.h>

#include "base/log.h"
#include "core/addrspace.h"
#include "hle/hle.h"

// Layout facts this file rests on:
//
// * x86-64 ELF thread-local storage, "variant II" (what FreeBSD and therefore the PS4 use): the
//   blocks of the modules that exist when the program starts lie below the thread pointer. The
//   first module's block ends exactly at the thread pointer; module k starts at
//       tp - offset(k),  offset(k) = round_up(offset(k-1) + size(k), align(k)),  offset(0) = 0.
//   The game's executable has no TLS relocations at all: its code holds the resulting constants
//   (tp-16, tp-32, ...) directly, so the executable must be the first module registered.
// * The word at tp[0] holds tp itself; "mov reg, fs:[0]" is how compiled code obtains tp.
// * Windows x64: the gs segment points at the thread's TEB, and the first 64 TLS slots of a thread
//   are an array of pointers at TEB+0x1480 (TlsSlots). "mov reg, gs:[0x1480 + 8*slot]" therefore
//   reads slot `slot` of the running thread, with the same instruction length as the fs form.
namespace Tls {
namespace {

constexpr u32 kTebTlsSlots = 0x1480; // offset of TlsSlots[64] inside the 64-bit TEB
constexpr u32 kTebSlotCount = 64;    // slots beyond these live in another array we cannot reach
constexpr u32 kMaxModules = 64;      // modules with thread-local data; the game has three
constexpr u64 kControlBlockSize = 0x100;
constexpr u64 kControlMagic = 0x4C544E5353ull; // "SSNTL"

// What sits at the thread pointer. Only `self` is visible to game code.
struct ControlBlock {
    void* self;      // tp[0] == tp
    void* dynamic;   // tp[1]: DynamicBlocks* of this thread, created on demand
    void* owner;     // tp[2]: free for the guest thread layer
    u64 region;      // start and size of the committed region that holds this thread's blocks
    u64 region_size;
    u64 magic;
};
static_assert(sizeof(ControlBlock) <= kControlBlockSize);
static_assert(offsetof(ControlBlock, self) == 0);

// Blocks of modules registered after the static layout was frozen (a library loaded while the
// game runs): one lazily allocated block per thread and module, found through tp[1].
struct DynamicBlocks {
    void* block[kMaxModules];
};

struct State {
    SRWLOCK lock = SRWLOCK_INIT;
    DWORD slot = TLS_OUT_OF_INDEXES;

    // Fixed arrays, so readers never see a reallocation. Entry i belongs to module index i + 1.
    ModuleTls modules[kMaxModules] = {};
    u64 offsets[kMaxModules] = {}; // distance from tp down to the block; 0 for dynamic modules
    std::atomic<u32> count{0};

    u32 static_count = 0; // modules that are part of the static layout
    u64 static_size = 0;
    u64 max_align = 16;
    bool frozen = false;  // set by the first CreateThreadBlock
    u64 region_size = 0;
    std::vector<u64> free_regions; // regions of threads that ended, reused for new threads
};

State& GetState() {
    static State* state = new State;
    return *state;
}

bool IsPowerOfTwo(u64 value) {
    return value != 0 && (value & (value - 1)) == 0;
}

ControlBlock* ControlOf(void* tp) {
    auto* control = static_cast<ControlBlock*>(tp);
    return (control != nullptr && control->magic == kControlMagic) ? control : nullptr;
}

} // namespace

bool Init(std::string* error) {
    State& state = GetState();
    if (state.slot != TLS_OUT_OF_INDEXES) {
        return true;
    }
    const DWORD slot = TlsAlloc();
    if (slot == TLS_OUT_OF_INDEXES || slot >= kTebSlotCount) {
        if (error != nullptr) {
            *error = "no Windows TLS slot below 64 is free (TlsAlloc gave " +
                     std::to_string(slot) + "); Tls::Init must run earlier";
        }
        if (slot != TLS_OUT_OF_INDEXES) {
            TlsFree(slot);
        }
        return false;
    }
    state.slot = slot;
    LOG_INFO("tls", "thread pointer lives in Windows TLS slot %lu (gs:[0x%x])", slot,
             static_cast<u32>(kTebTlsSlots + 8 * slot));
    return true;
}

u32 RegisterModule(const ModuleTls& m) {
    State& state = GetState();
    AcquireSRWLockExclusive(&state.lock);
    const u32 position = state.count.load(std::memory_order_relaxed);
    if (position >= kMaxModules) {
        ReleaseSRWLockExclusive(&state.lock);
        LOG_ERROR("tls", "more than %u modules with thread-local data", kMaxModules);
        return 0;
    }
    ModuleTls module = m;
    if (!IsPowerOfTwo(module.align)) {
        if (module.align != 0) {
            LOG_ERROR("tls", "module TLS alignment 0x%llx is not a power of two; using 16",
                      module.align);
            module.align = 16;
        } else {
            module.align = 1;
        }
    }
    if (module.init_size > module.total_size) {
        LOG_ERROR("tls", "module TLS template (0x%llx bytes) is larger than its block (0x%llx)",
                  module.init_size, module.total_size);
        module.init_size = module.total_size;
    }
    state.modules[position] = module;
    const bool is_static = !state.frozen;
    if (is_static) {
        const u64 offset = AlignUp(state.static_size + module.total_size, module.align);
        state.offsets[position] = offset;
        state.static_size = offset;
        if (module.align > state.max_align) {
            state.max_align = module.align;
        }
    } else {
        state.offsets[position] = 0;
    }
    state.count.store(position + 1, std::memory_order_release);
    const u64 offset = state.offsets[position];
    ReleaseSRWLockExclusive(&state.lock);

    if (is_static) {
        LOG_DEBUG("tls", "module %u: block of 0x%llx bytes (0x%llx initialised, align 0x%llx) at tp-0x%llx",
                  position + 1, module.total_size, module.init_size, module.align, offset);
    } else {
        LOG_INFO("tls", "module %u registered after the first thread started: its 0x%llx-byte "
                        "block is allocated per thread on first use",
                 position + 1, module.total_size);
    }
    return position + 1;
}

u64 StaticOffset(u32 index) {
    const State& state = GetState();
    if (index == 0 || index > state.count.load(std::memory_order_acquire)) {
        LOG_ERROR("tls", "StaticOffset of unknown TLS module %u", index);
        return 0;
    }
    return state.offsets[index - 1];
}

u64 StaticSize() {
    return GetState().static_size;
}

void* CreateThreadBlock() {
    State& state = GetState();
    AcquireSRWLockExclusive(&state.lock);
    if (!state.frozen) {
        state.frozen = true;
        state.static_count = state.count.load(std::memory_order_relaxed);
        state.region_size = AlignUp(state.static_size + kControlBlockSize + state.max_align,
                                    AddrSpace::kPageSize);
    }
    u64 region = 0;
    if (!state.free_regions.empty()) {
        region = state.free_regions.back();
        state.free_regions.pop_back();
    }
    const u64 region_size = state.region_size;
    ReleaseSRWLockExclusive(&state.lock);

    if (region != 0) {
        std::memset(reinterpret_cast<void*>(region), 0, region_size);
    } else {
        region = AddrSpace::ReserveRuntime(region_size, AddrSpace::kPageSize);
        if (region == 0 ||
            !AddrSpace::Commit(region, region_size, AddrSpace::kRead | AddrSpace::kWrite)) {
            LOG_ERROR("tls", "cannot allocate 0x%llx bytes for a thread's TLS block", region_size);
            return nullptr;
        }
    }

    const u64 tp = AlignDown(region + region_size - kControlBlockSize, state.max_align);
    for (u32 i = 0; i < state.static_count; ++i) {
        const ModuleTls& module = state.modules[i];
        if (module.init_size != 0) {
            std::memcpy(reinterpret_cast<void*>(tp - state.offsets[i]),
                        reinterpret_cast<const void*>(module.image_addr), module.init_size);
        }
    }
    auto* control = reinterpret_cast<ControlBlock*>(tp);
    control->self = control;
    control->dynamic = nullptr;
    control->owner = nullptr;
    control->region = region;
    control->region_size = region_size;
    control->magic = kControlMagic;
    return control;
}

void DestroyThreadBlock(void* tp) {
    ControlBlock* control = ControlOf(tp);
    if (control == nullptr) {
        if (tp != nullptr) {
            LOG_ERROR("tls", "DestroyThreadBlock(%p): not a thread block", tp);
        }
        return;
    }
    if (auto* dynamic = static_cast<DynamicBlocks*>(control->dynamic)) {
        for (void* block : dynamic->block) {
            if (block != nullptr) {
                _aligned_free(block);
            }
        }
        std::free(dynamic);
    }
    const u64 region = control->region;
    control->magic = 0;
    State& state = GetState();
    AcquireSRWLockExclusive(&state.lock);
    state.free_regions.push_back(region);
    ReleaseSRWLockExclusive(&state.lock);
}

void SetThreadPointer(void* tp) {
    const State& state = GetState();
    if (state.slot == TLS_OUT_OF_INDEXES) {
        LOG_ERROR("tls", "SetThreadPointer before Tls::Init");
        return;
    }
    TlsSetValue(state.slot, tp);
}

void* ThreadPointer() {
    const State& state = GetState();
    if (state.slot == TLS_OUT_OF_INDEXES) {
        return nullptr;
    }
    // TlsGetValue clears the thread's last-error value; callers never rely on it across this.
    return TlsGetValue(state.slot);
}

void* GetAddr(u64 module_index, u64 offset) {
    State& state = GetState();
    void* tp = ThreadPointer();
    if (tp == nullptr) {
        LOG_ERROR("tls", "TLS address asked for (module %llu, offset 0x%llx) on a thread that "
                         "has no thread block", module_index, offset);
        return nullptr;
    }
    if (module_index == 0 || module_index > state.count.load(std::memory_order_acquire)) {
        LOG_ERROR("tls", "TLS address asked for unknown module %llu (offset 0x%llx)", module_index,
                  offset);
        return nullptr;
    }
    const u32 position = static_cast<u32>(module_index - 1);
    if (position < state.static_count) {
        return static_cast<u8*>(tp) - state.offsets[position] + offset;
    }

    // A module registered after the layout was frozen.
    ControlBlock* control = ControlOf(tp);
    if (control == nullptr) {
        LOG_ERROR("tls", "thread pointer %p is not one of our thread blocks", tp);
        return nullptr;
    }
    auto* dynamic = static_cast<DynamicBlocks*>(control->dynamic);
    if (dynamic == nullptr) {
        dynamic = static_cast<DynamicBlocks*>(std::calloc(1, sizeof(DynamicBlocks)));
        if (dynamic == nullptr) {
            LOG_ERROR("tls", "out of memory for a thread's dynamic TLS table");
            return nullptr;
        }
        control->dynamic = dynamic;
    }
    void*& block = dynamic->block[position];
    if (block == nullptr) {
        const ModuleTls& module = state.modules[position];
        const size_t size = static_cast<size_t>(module.total_size != 0 ? module.total_size : 1);
        const size_t align = static_cast<size_t>(module.align > 16 ? module.align : 16);
        void* fresh = _aligned_malloc(size, align);
        if (fresh == nullptr) {
            LOG_ERROR("tls", "out of memory for a 0x%zx-byte dynamic TLS block", size);
            return nullptr;
        }
        std::memset(fresh, 0, size);
        if (module.init_size != 0) {
            std::memcpy(fresh, reinterpret_cast<const void*>(module.image_addr), module.init_size);
        }
        block = fresh;
    }
    return static_cast<u8*>(block) + offset;
}

u32 PatchCode(u8* code, u64 size) {
    const State& state = GetState();
    if (state.slot == TLS_OUT_OF_INDEXES) {
        LOG_ERROR("tls", "PatchCode before Tls::Init: nothing rewritten");
        return 0;
    }
    // From: 64 REX.W 8B modrm 25 00 00 00 00      mov r64, fs:[0]
    //   to: 65 REX.W 8B modrm 25 <disp32>         mov r64, gs:[0x1480 + 8*slot]
    // REX.W is 48 (rax..rdi) or 4C (r8..r15); modrm has mod=00, r/m=100 (a SIB byte follows) and
    // the register in bits 3..5; SIB 25 means "no base, no index, 32-bit displacement".
    const u32 displacement = kTebTlsSlots + 8 * state.slot;
    constexpr u64 kLength = 9;
    u32 rewritten = 0;
    u64 i = 0;
    while (size >= kLength && i <= size - kLength) {
        const auto* hit = static_cast<const u8*>(std::memchr(code + i, 0x64, size - kLength - i + 1));
        if (hit == nullptr) {
            break;
        }
        i = static_cast<u64>(hit - code);
        u8* p = code + i;
        if ((p[1] == 0x48 || p[1] == 0x4C) && p[2] == 0x8B && (p[3] & 0xC7) == 0x04 &&
            p[4] == 0x25 && p[5] == 0 && p[6] == 0 && p[7] == 0 && p[8] == 0) {
            p[0] = 0x65;
            std::memcpy(p + 5, &displacement, sizeof(displacement));
            ++rewritten;
            i += kLength;
        } else {
            ++i;
        }
    }
    return rewritten;
}

} // namespace Tls

namespace {

// The argument of __tls_get_addr on x86-64: which module, and the offset inside its block. The
// module number is what the DTPMOD64 relocation stored (Tls::RegisterModule's index).
struct TlsIndex {
    u64 module;
    u64 offset;
};
static_assert(sizeof(TlsIndex) == 16);
static_assert(offsetof(TlsIndex, offset) == 8);

// PS4 libkernel __tls_get_addr: address of a thread-local variable of the calling thread. The
// game's libc.prx and libSceFios2.prx reach all their thread-local data through it.
PS4_ABI void* Ps4TlsGetAddr(TlsIndex* index) {
    return Tls::GetAddr(index->module, index->offset);
}
HLE_FUNCTION("libkernel", "__tls_get_addr", Ps4TlsGetAddr);

} // namespace
