// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <cstddef>
#include <cstdint>

using u8 = std::uint8_t;
using u16 = std::uint16_t;
using u32 = std::uint32_t;
using u64 = std::uint64_t;
using s8 = std::int8_t;
using s16 = std::int16_t;
using s32 = std::int32_t;
using s64 = std::int64_t;

// The game's code was compiled for the System V AMD64 calling convention (arguments in rdi, rsi,
// rdx, rcx, r8, r9). Every function the game calls into, and every function pointer through which
// we call the game, carries this attribute; the compiler then converts between the two worlds.
#define PS4_ABI __attribute__((sysv_abi))

constexpr u64 operator""_KB(unsigned long long v) { return v << 10; }
constexpr u64 operator""_MB(unsigned long long v) { return v << 20; }
constexpr u64 operator""_GB(unsigned long long v) { return v << 30; }

template <typename T>
constexpr T AlignUp(T value, u64 align) {
    return static_cast<T>((static_cast<u64>(value) + align - 1) & ~(align - 1));
}
template <typename T>
constexpr T AlignDown(T value, u64 align) {
    return static_cast<T>(static_cast<u64>(value) & ~(align - 1));
}
