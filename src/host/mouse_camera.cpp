// SPDX-License-Identifier: GPL-3.0-or-later
#include "host/mouse_camera.h"

#include "host/input_tape.h"

#include <atomic>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <vector>

#include <windows.h>

#include "base/log.h"
#include "core/addrspace.h"
#include "core/modules.h"
#include "core/runtime.h"

namespace Host::MouseCamera {
namespace {

constexpr const char* kLog = "host.mouse";

// Offsets in eboot.bin (update 1.07), from the owner's legacy build's study of the camera code:
//   0x14ebc5  vmovups [rsp+0x100], xmm0    (9 bytes)  the two stores around the one replaced:
//   0x14ebce  vmovups [r13+0x330], xmm0    (9 bytes)  xmm0 = (pan, tilt, 0, 0), r13 = the camera
//   0x14ebd7  vmovdqu [r13+0x340], xmm1    (9 bytes)  only checked, never changed
// At 0x14ebce rax, r11, xmm2..xmm5 and the flags hold nothing that is read again: up to the call at
// 0x14ebfa only xmm0 and xmm1 are used (vmovss, vaddss, vmulss: none reads the flags), and a call
// takes no flags. [rsp+0x50] is the context whose +0x1c0 pair, with the camera data's +0x1c0 pair
// (r12), bounds the tilt; the function itself reads through it further on, on both of its paths
// (0x14ecc2, 0x14ed38). Checked in the disassembly, 21/11/2026.
constexpr u64 kCheckFrom = 0x14ebc5;
constexpr u64 kStore = 0x14ebce;
constexpr u8 kExpected[27] = {0xc5, 0xf8, 0x11, 0x84, 0x24, 0x00, 0x01, 0x00, 0x00,  // [rsp+0x100]
                              0xc4, 0xc1, 0x78, 0x11, 0x85, 0x30, 0x03, 0x00, 0x00,  // [r13+0x330]
                              0xc4, 0xc1, 0x7a, 0x7f, 0x8d, 0x40, 0x03, 0x00, 0x00}; // [r13+0x340]
constexpr u64 kInvertX = 0xefb3cd; // the game's options: invert the camera's x / y (bytes)
constexpr u64 kInvertY = 0xefb3ce;
constexpr u64 kNoFollow = 0xe16c40; // byte: the camera stops swinging back behind the player

// Shared with the routine: the motion to add (pan, tilt as two floats in one word, swapped with 0
// by the routine) and a count of camera updates.
struct alignas(64) Mailbox {
    std::atomic<u64> motion{0};
    std::atomic<u32> updates{0};
};
static_assert(offsetof(Mailbox, motion) == 0 && offsetof(Mailbox, updates) == 8, "the routine's offsets");
static_assert(sizeof(std::atomic<u64>) == 8 && std::atomic<u64>::is_always_lock_free);

Mailbox* g_mailbox = nullptr;
u64 g_base = 0;
std::atomic<float> g_degrees_per_100{5.12f};
std::atomic<float> g_factor{1.0f}; // SetFactor
std::atomic<u32> g_seen_updates{0};
std::atomic<u64> g_seen_at_ms{0};

// x86-64 bytes for the routine, written here (no assembler library in the project).
struct Code {
    std::vector<u8> bytes;
    void Put(std::initializer_list<u8> b) { bytes.insert(bytes.end(), b); }
    void Put64(u64 v) {
        for (u32 i = 0; i < 8; ++i) {
            bytes.push_back(static_cast<u8>(v >> (8 * i)));
        }
    }
    void Put32(u32 v) {
        for (u32 i = 0; i < 4; ++i) {
            bytes.push_back(static_cast<u8>(v >> (8 * i)));
        }
    }
};

// The routine, at `at`: takes the motion (0 when none: then exactly the game's own store), adds it
// to (pan, tilt), keeps the tilt within the game's bounds (not pulling it in if it is already
// outside them), does the store and goes back after it.
std::vector<u8> Routine(u64 at, u64 mailbox, u64 back, bool bound_tilt) {
    Code c;
    c.Put({0x49, 0xbb});                   // mov r11, mailbox
    c.Put64(mailbox);
    c.Put({0x41, 0xff, 0x43, 0x08});       // inc dword [r11+8]          (updates)
    c.Put({0x31, 0xc0});                   // xor eax, eax
    c.Put({0x49, 0x87, 0x03});             // xchg [r11], rax            (take the motion)
    c.Put({0x48, 0x85, 0xc0});             // test rax, rax
    c.Put({0x74, 0x00});                   // jz store                   (patched below)
    const size_t jump_at = c.bytes.size();
    c.Put({0xc4, 0xe1, 0xf9, 0x6e, 0xd0}); // vmovq xmm2, rax            (pan, tilt, 0, 0)
    c.Put({0xc5, 0xf8, 0x58, 0xda});       // vaddps xmm3, xmm0, xmm2
    if (bound_tilt) {
        c.Put({0x48, 0x8b, 0x44, 0x24, 0x50});                         // mov rax, [rsp+0x50]
        c.Put({0xc4, 0xc1, 0x7b, 0x10, 0xa4, 0x24, 0xc0, 0x01, 0, 0}); // vmovsd xmm4, [r12+0x1c0]
        c.Put({0xc5, 0xfb, 0x10, 0x90, 0xc0, 0x01, 0, 0});             // vmovsd xmm2, [rax+0x1c0]
        c.Put({0xc5, 0xd8, 0x5f, 0xea});                               // vmaxps xmm5, xmm4, xmm2
        c.Put({0xc5, 0xd8, 0x5d, 0xe2});                               // vminps xmm4, xmm4, xmm2
        c.Put({0xc4, 0xe3, 0x79, 0x04, 0xed, 0x00}); // vpermilps xmm5, xmm5, 0x00  the higher lower bound
        c.Put({0xc4, 0xe3, 0x79, 0x04, 0xe4, 0x55}); // vpermilps xmm4, xmm4, 0x55  the lower upper bound
        c.Put({0xc5, 0xd0, 0x5d, 0xe8});             // vminps xmm5, xmm5, xmm0     low = min(bound, now)
        c.Put({0xc5, 0xd8, 0x5f, 0xe0});             // vmaxps xmm4, xmm4, xmm0     high = max(bound, now)
        c.Put({0xc5, 0xd8, 0x5d, 0xd3});             // vminps xmm2, xmm4, xmm3
        c.Put({0xc5, 0xe8, 0x5f, 0xd5});             // vmaxps xmm2, xmm2, xmm5     the new values, bounded
        c.Put({0xc4, 0xe3, 0x61, 0x0c, 0xc2, 0x02}); // vblendps xmm0, xmm3, xmm2, 2: pan free, tilt bounded
    } else {
        c.Put({0xc5, 0xf8, 0x28, 0xc3}); // vmovaps xmm0, xmm3
    }
    if (c.bytes.size() - jump_at > 127) {
        return {}; // too far for the short jump
    }
    c.bytes[jump_at - 1] = static_cast<u8>(c.bytes.size() - jump_at);
    c.Put({0xc4, 0xc1, 0x78, 0x11, 0x85, 0x30, 0x03, 0x00, 0x00}); // vmovups [r13+0x330], xmm0 (the game's)
    c.Put({0xe9});                                                  // jmp back
    c.Put32(static_cast<u32>(static_cast<s64>(back) - static_cast<s64>(at + c.bytes.size() + 4)));
    return c.bytes;
}

u64 NowMs() {
    return GetTickCount64();
}

} // namespace

void Install() {
    const Config::Settings& config = Config::Get();
    const Modules::Module* main_module = Modules::Main();
    if (!config.mouse_camera || main_module == nullptr) {
        return;
    }
    g_degrees_per_100.store(config.mouse_camera_speed);
    const u64 base = main_module->base;
    if (main_module->size < kInvertY + 1 ||
        std::memcmp(reinterpret_cast<const void*>(base + kCheckFrom), kExpected, sizeof(kExpected)) != 0) {
        LOG_WARN(kLog, "mouse camera: the game's camera code at %#llx is not the expected one: the mouse tilts "
                       "the right stick instead", base + kStore);
        return;
    }
    // A page of ours within reach of a 32-bit jump from the game's code: in the image area, after it.
    const u64 page = AddrSpace::Reserve(base + ((main_module->size + 0xFFFFF) & ~0xFFFFFull) + 0x4000000,
                                        AddrSpace::kPageSize, AddrSpace::kPageSize, false);
    const s64 distance = static_cast<s64>(page) - static_cast<s64>(base + kStore);
    if (page == 0 || distance > 0x70000000 || distance < -0x70000000 ||
        !AddrSpace::Commit(page, AddrSpace::kPageSize, AddrSpace::kRead | AddrSpace::kWrite | AddrSpace::kExec)) {
        LOG_WARN(kLog, "mouse camera: no room for the routine near the game's code: the mouse tilts the right stick");
        return;
    }
    g_mailbox = new (reinterpret_cast<void*>(page)) Mailbox();
    const u64 routine = page + 64;
    const std::vector<u8> code = Routine(routine, page, base + kStore + 9, config.mouse_camera_bound);
    if (code.empty() || code.size() > AddrSpace::kPageSize - 64) {
        LOG_WARN(kLog, "mouse camera: the routine could not be built: the mouse tilts the right stick");
        return;
    }
    std::memcpy(reinterpret_cast<void*>(routine), code.data(), code.size());
    // The store becomes a jump to the routine (5 bytes) and a 4-byte no-op.
    u8 jump[9] = {0xe9, 0, 0, 0, 0, 0x0f, 0x1f, 0x40, 0x00};
    const u32 relative = static_cast<u32>(static_cast<s64>(routine) - static_cast<s64>(base + kStore + 5));
    std::memcpy(jump + 1, &relative, 4);
    DWORD before = 0;
    void* site = reinterpret_cast<void*>(base + kStore);
    if (!VirtualProtect(site, sizeof(jump), PAGE_EXECUTE_READWRITE, &before)) {
        LOG_WARN(kLog, "mouse camera: the game's code could not be changed: the mouse tilts the right stick");
        return;
    }
    std::memcpy(site, jump, sizeof(jump));
    VirtualProtect(site, sizeof(jump), before, &before);
    FlushInstructionCache(GetCurrentProcess(), site, sizeof(jump));
    FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<void*>(routine), code.size());
    g_base = base;
    LOG_INFO(kLog, "mouse camera: on (%.2f degrees per 100 counts; - and = change it); routine of %zu bytes at %#llx",
             g_degrees_per_100.load(), code.size(), routine);
}

bool Active() {
    if (g_mailbox == nullptr) {
        return false;
    }
    const u32 updates = g_mailbox->updates.load(std::memory_order_relaxed);
    const u64 now = NowMs();
    if (updates != g_seen_updates.load(std::memory_order_relaxed)) {
        g_seen_updates.store(updates, std::memory_order_relaxed);
        g_seen_at_ms.store(now, std::memory_order_relaxed);
    }
    return now - g_seen_at_ms.load(std::memory_order_relaxed) < 200; // the camera updated lately
}

void AddPan(float radians) {
    if (g_mailbox == nullptr || radians == 0.0f || !Active()) {
        return;
    }
    *reinterpret_cast<volatile u8*>(g_base + kNoFollow) = 1;
    u64 old = g_mailbox->motion.load(std::memory_order_relaxed);
    for (;;) {
        const float old_pan = std::bit_cast<float>(static_cast<u32>(old));
        const u64 packed = static_cast<u64>(std::bit_cast<u32>(std::fmax(-1.0f, std::fmin(1.0f, old_pan + radians)))) |
                           (old & 0xFFFFFFFF00000000ull);
        if (g_mailbox->motion.compare_exchange_weak(old, packed, std::memory_order_relaxed)) {
            break;
        }
    }
}

void AddMotion(s32 dx, s32 dy) {
    if (g_mailbox == nullptr || (dx == 0 && dy == 0)) {
        return;
    }
    if (!Active()) {
        g_mailbox->motion.store(0, std::memory_order_relaxed); // a menu or a scene: nothing piles up
        return;
    }
    InputTape::NoteMouse(dx, dy); // input_record: the turns the camera really got
    const auto byte_at = [](u64 offset) { return *reinterpret_cast<const volatile u8*>(g_base + offset); };
    const float radians = g_degrees_per_100.load() * g_factor.load(std::memory_order_relaxed) / 100.0f * 3.14159265f / 180.0f;
    float pan = -static_cast<float>(dx) * radians;
    float tilt = static_cast<float>(dy) * radians; // the mouse pushed up looks up with the game's "Normal"
    pan = byte_at(kInvertX) != 0 ? -pan : pan;
    tilt = byte_at(kInvertY) != 0 ? -tilt : tilt;
    pan = Config::Get().mouse_camera_flip_x ? -pan : pan;
    tilt = Config::Get().mouse_camera_flip_y ? -tilt : tilt;
    // The camera swings back behind the player unless told the player is steering it (the right
    // stick tells it through the game's own path; the mouse does here).
    *reinterpret_cast<volatile u8*>(g_base + kNoFollow) = 1;
    u64 old = g_mailbox->motion.load(std::memory_order_relaxed);
    for (;;) {
        const float old_pan = std::bit_cast<float>(static_cast<u32>(old));
        const float old_tilt = std::bit_cast<float>(static_cast<u32>(old >> 32));
        const float new_pan = std::fmax(-1.0f, std::fmin(1.0f, old_pan + pan)); // at most a radian a frame
        const float new_tilt = std::fmax(-1.0f, std::fmin(1.0f, old_tilt + tilt));
        const u64 packed = static_cast<u64>(std::bit_cast<u32>(new_pan)) |
                           (static_cast<u64>(std::bit_cast<u32>(new_tilt)) << 32);
        if (g_mailbox->motion.compare_exchange_weak(old, packed, std::memory_order_relaxed)) {
            break;
        }
    }
}

void SetFactor(float factor) {
    g_factor.store(factor, std::memory_order_relaxed);
}

float ScaleSpeed(float factor) {
    float speed = g_degrees_per_100.load() * factor;
    speed = speed < 0.25f ? 0.25f : speed > 100.0f ? 100.0f : speed;
    g_degrees_per_100.store(speed);
    return speed;
}

} // namespace Host::MouseCamera
