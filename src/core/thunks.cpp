// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/runtime.h"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <string>
#include <unordered_map>
#include <vector>

#include <windows.h>

#include "base/log.h"
#include "core/addrspace.h"
#include "hle/hle.h"

// Stand-ins for imports nothing provides.
//
// A missing function gets a 16-byte stub of machine code, assembled here at run time. The game
// calls it like the real function (System V convention); the stub loads its own number and jumps
// to one shared trampoline, which saves the six integer argument registers and calls a C++
// function. That function counts the call, logs it, and the game gets 0 back.
//
// A missing object gets zero-filled memory.
//
// All of it lives in the runtime area, so game code reaches it like any other address. The code
// pages stay readable, writable and executable for the life of the process: stubs are added while
// other threads may be running through existing ones, so the protection is never toggled.
namespace Thunks {
namespace {

constexpr u32 kMaxStubs = 4096; // the game and its two libraries import 413 system functions
constexpr u64 kStubSize = 16;
constexpr u64 kCommonSize = AddrSpace::kPageSize; // the shared trampoline has the first page
constexpr u64 kCodeSize = kCommonSize + kMaxStubs * kStubSize;
constexpr u64 kObjectChunk = 64_KB;
constexpr u64 kMinObjectSize = 0x100; // imported objects rarely say how big they are

struct Stub {
    std::string library;
    std::string nid;
    std::string name; // from the registry or the dictionary; empty when nobody knows the NID
    std::atomic<u64> calls{0};
    u64 last_args[6] = {}; // diagnostic only, written without a lock
    u64 last_caller = 0;
};

struct Object {
    std::string library;
    std::string nid;
    u64 address;
    u64 size;
};

struct State {
    SRWLOCK lock = SRWLOCK_INIT;
    u64 code = 0;          // start of the code region (shared trampoline)
    Stub* stubs = nullptr; // kMaxStubs records; record i belongs to the stub at StubAddress(i)
    std::atomic<u32> stub_count{0};
    std::unordered_map<std::string, u32> stub_index;  // "library#nid" -> stub number
    std::unordered_map<std::string, u64> object_addr; // "library#nid" -> placeholder address
    std::vector<Object> objects;
    u64 object_cursor = 0; // bump allocation inside the current chunk of placeholder memory
    u64 object_end = 0;
};

State& GetState() {
    static State* state = new State;
    return *state;
}

u64 StubAddress(const State& state, u32 index) {
    return state.code + kCommonSize + index * kStubSize;
}

std::string Key(std::string_view library, std::string_view nid) {
    std::string key{library};
    key += '#';
    key += nid;
    return key;
}

std::string Label(const Stub& stub) {
    std::string label = stub.library + ":";
    label += stub.name.empty() ? "?" : stub.name;
    label += " [" + stub.nid + "]";
    return label;
}

// Called by the shared trampoline, in the game's calling convention. `args` points at the six
// integer argument registers as the game set them (rdi, rsi, rdx, rcx, r8, r9); floating-point
// and stack arguments are not captured.
PS4_ABI u64 OnMissingCall(u32 index, const u64* args, u64 return_address) {
    State& state = GetState();
    if (index >= state.stub_count.load(std::memory_order_acquire)) {
        LOG_ERROR("import", "call through stub number %u, which does not exist (from %s)", index,
                  Modules::Describe(return_address).c_str());
        return 0;
    }
    Stub& stub = state.stubs[index];
    const u64 earlier = stub.calls.fetch_add(1, std::memory_order_relaxed);
    std::memcpy(stub.last_args, args, sizeof(stub.last_args));
    stub.last_caller = return_address;

    const bool trace = Config::Get().trace_imports;
    if (earlier == 0 || trace) {
        const Log::Level level = earlier == 0 ? Log::Level::Warn : Log::Level::Info;
        Log::Write(level, "import",
                   "MISSING %s(0x%llx, 0x%llx, 0x%llx, 0x%llx, 0x%llx, 0x%llx) from %s -> 0%s",
                   Label(stub).c_str(), args[0], args[1], args[2], args[3], args[4], args[5],
                   Modules::Describe(return_address).c_str(),
                   (earlier == 0 && !trace) ? " (first call; later ones are only counted)" : "");
    }
    return 0;
}

void Emit(u8*& p, std::initializer_list<u8> bytes) {
    for (const u8 b : bytes) {
        *p++ = b;
    }
}

// The shared trampoline. On entry the stack is as the game's call left it (return address on
// top, so rsp is 8 above a multiple of 16) and eax holds the stub number.
void EmitCommon(u8* p) {
    Emit(p, {0x55});                   // push rbp
    Emit(p, {0x48, 0x89, 0xE5});       // mov  rbp, rsp
    Emit(p, {0x41, 0x51});             // push r9          6th argument
    Emit(p, {0x41, 0x50});             // push r8          5th
    Emit(p, {0x51});                   // push rcx         4th
    Emit(p, {0x52});                   // push rdx         3rd
    Emit(p, {0x56});                   // push rsi         2nd
    Emit(p, {0x57});                   // push rdi         1st; rsp is now a multiple of 16 and
                                       //                  points at the six saved registers
    Emit(p, {0x89, 0xC7});             // mov  edi, eax    handler argument 1: stub number
    Emit(p, {0x48, 0x89, 0xE6});       // mov  rsi, rsp    argument 2: the saved registers
    Emit(p, {0x48, 0x8B, 0x55, 0x08}); // mov  rdx, [rbp+8]  argument 3: the game's return address
    Emit(p, {0x48, 0xB8});             // mov  rax, imm64  address of OnMissingCall
    const u64 handler = reinterpret_cast<u64>(&OnMissingCall);
    std::memcpy(p, &handler, sizeof(handler));
    p += sizeof(handler);
    Emit(p, {0xFF, 0xD0});             // call rax         returns 0 in rax
    Emit(p, {0x31, 0xD2});             // xor  edx, edx    upper half of a 128-bit integer result
    Emit(p, {0x0F, 0x57, 0xC0});       // xorps xmm0, xmm0 a floating-point result is 0.0 too
    Emit(p, {0x48, 0x89, 0xEC});       // mov  rsp, rbp
    Emit(p, {0x5D});                   // pop  rbp
    Emit(p, {0xC3});                   // ret
}

void EmitStub(const State& state, u32 index) {
    u8* p = reinterpret_cast<u8*>(StubAddress(state, index));
    const u8* start = p;
    Emit(p, {0xB8});                   // mov eax, imm32   this stub's number
    std::memcpy(p, &index, sizeof(index));
    p += sizeof(index);
    Emit(p, {0xE9});                   // jmp rel32        to the shared trampoline
    const s64 distance = static_cast<s64>(state.code) - static_cast<s64>(reinterpret_cast<u64>(p) + 4);
    const s32 rel = static_cast<s32>(distance);
    std::memcpy(p, &rel, sizeof(rel));
    p += sizeof(rel);
    while (static_cast<u64>(p - start) < kStubSize) {
        Emit(p, {0xCC});               // int3 padding up to 16 bytes
    }
    FlushInstructionCache(GetCurrentProcess(), start, kStubSize);
}

} // namespace

bool Init(std::string* error) {
    State& state = GetState();
    if (state.code != 0) {
        return true;
    }
    const u64 size = AlignUp(kCodeSize, AddrSpace::kPageSize);
    const u64 code = AddrSpace::ReserveRuntime(size, AddrSpace::kPageSize);
    if (code == 0 || !AddrSpace::Commit(code, size, AddrSpace::kRead | AddrSpace::kWrite |
                                                        AddrSpace::kExec)) {
        if (error != nullptr) {
            *error = "cannot allocate the import stub area in the runtime range";
        }
        return false;
    }
    std::memset(reinterpret_cast<void*>(code), 0xCC, size); // int3 everywhere that is not a stub
    EmitCommon(reinterpret_cast<u8*>(code));
    FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<void*>(code), size);
    state.stubs = new Stub[kMaxStubs];
    state.code = code;
    return true;
}

u64 MissingFunction(std::string_view library, std::string_view nid) {
    State& state = GetState();
    if (state.code == 0) {
        LOG_ERROR("import", "MissingFunction before Thunks::Init");
        return 0;
    }
    const std::string key = Key(library, nid);
    AcquireSRWLockExclusive(&state.lock);
    u64 address = 0;
    const auto found = state.stub_index.find(key);
    if (found != state.stub_index.end()) {
        address = StubAddress(state, found->second);
    } else {
        const u32 index = state.stub_count.load(std::memory_order_relaxed);
        if (index < kMaxStubs) {
            Stub& stub = state.stubs[index];
            stub.library = library;
            stub.nid = nid;
            stub.name = Hle::NameOf(nid);
            EmitStub(state, index);
            state.stub_index.emplace(key, index);
            state.stub_count.store(index + 1, std::memory_order_release);
            address = StubAddress(state, index);
        }
    }
    ReleaseSRWLockExclusive(&state.lock);
    if (address == 0) {
        LOG_ERROR("import", "out of import stubs (%u): %s is left unbound", kMaxStubs, key.c_str());
    }
    return address;
}

u64 MissingObject(std::string_view library, std::string_view nid, u64 size) {
    State& state = GetState();
    const std::string key = Key(library, nid);
    const u64 wanted = AlignUp(size < kMinObjectSize ? kMinObjectSize : size, 16);

    AcquireSRWLockExclusive(&state.lock);
    u64 address = 0;
    const auto found = state.object_addr.find(key);
    if (found != state.object_addr.end()) {
        address = found->second;
    } else {
        if (state.object_cursor == 0 || state.object_end - state.object_cursor < wanted) {
            const u64 chunk = AlignUp(wanted > kObjectChunk ? wanted : kObjectChunk,
                                      AddrSpace::kPageSize);
            const u64 base = AddrSpace::ReserveRuntime(chunk, AddrSpace::kPageSize);
            if (base != 0 && AddrSpace::Commit(base, chunk, AddrSpace::kRead | AddrSpace::kWrite)) {
                state.object_cursor = base;
                state.object_end = base + chunk;
            } else {
                state.object_cursor = state.object_end = 0;
            }
        }
        if (state.object_cursor != 0) {
            address = state.object_cursor;
            state.object_cursor += wanted;
            state.object_addr.emplace(key, address);
            state.objects.push_back(Object{std::string{library}, std::string{nid}, address, wanted});
        }
    }
    ReleaseSRWLockExclusive(&state.lock);
    if (address == 0) {
        LOG_ERROR("import", "cannot allocate a placeholder for object %s", key.c_str());
    }
    return address;
}

void LogSummary() {
    State& state = GetState();
    if (state.stubs == nullptr) {
        return;
    }
    struct Line {
        u64 calls;
        u32 index;
    };
    std::vector<Line> called;
    const u32 count = state.stub_count.load(std::memory_order_acquire);
    u64 total = 0;
    for (u32 i = 0; i < count; ++i) {
        const u64 calls = state.stubs[i].calls.load(std::memory_order_relaxed);
        if (calls != 0) {
            called.push_back(Line{calls, i});
            total += calls;
        }
    }
    std::sort(called.begin(), called.end(), [](const Line& a, const Line& b) {
        return a.calls != b.calls ? a.calls > b.calls : a.index < b.index;
    });

    LOG_INFO("import", "missing functions: %u stubs handed out, %zu of them called (%llu calls)",
             count, called.size(), total);
    for (const Line& line : called) {
        LOG_INFO("import", "  %10llu x %s", line.calls, Label(state.stubs[line.index]).c_str());
    }

    AcquireSRWLockShared(&state.lock);
    const std::vector<Object> objects = state.objects;
    ReleaseSRWLockShared(&state.lock);
    if (!objects.empty()) {
        LOG_INFO("import", "missing objects given zero-filled memory (reads are not counted): %zu",
                 objects.size());
        for (const Object& object : objects) {
            const std::string_view name = Hle::NameOf(object.nid);
            LOG_INFO("import", "  %s:%.*s [%s] at 0x%llx (0x%llx bytes)", object.library.c_str(),
                     static_cast<int>(name.size()), name.data(), object.nid.c_str(), object.address,
                     object.size);
        }
    }
}

// For the unit tests (src/tests/core_*.cpp declare it themselves): what the stub at
// `stub_address` has seen so far. `last_args` receives six values.
namespace Testing {
bool Inspect(u64 stub_address, u64* calls, u64* last_args, u64* last_caller) {
    State& state = GetState();
    const u64 first = StubAddress(state, 0);
    if (state.code == 0 || stub_address < first || (stub_address - first) % kStubSize != 0) {
        return false;
    }
    const u64 index = (stub_address - first) / kStubSize;
    if (index >= state.stub_count.load(std::memory_order_acquire)) {
        return false;
    }
    const Stub& stub = state.stubs[index];
    *calls = stub.calls.load(std::memory_order_relaxed);
    std::memcpy(last_args, stub.last_args, sizeof(stub.last_args));
    *last_caller = stub.last_caller;
    return true;
}
} // namespace Testing

} // namespace Thunks
