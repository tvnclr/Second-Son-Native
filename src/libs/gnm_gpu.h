// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "base/types.h"

// The stand-in GPU (src/libs/gnm_gpu.cpp): reads the command buffers the game submits and does,
// at once, everything in them that a game can observe from the CPU without a picture: writes to
// memory (labels, fences, copies), end-of-pipe and release-memory interrupts, and flips.
// Draws and dispatches are counted and skipped. The real command reader of a later milestone
// replaces this file and keeps the same three entry points.
namespace Gpu {

// Interrupt identifiers as the game registers them with sceGnmAddEqEvent.
inline constexpr u64 kInterruptComputeReleaseMem0 = 0x00; // + compute pipe number (0..6)
inline constexpr u64 kInterruptGraphicsEndOfPipe = 0x40;

// One pair of command buffers of a graphics submission: the draw buffer and, optionally, the
// constant buffer that goes with it. Sizes in 32-bit words.
void SubmitGraphics(const u32* draw_words, u32 draw_count, const u32* constant_words,
                    u32 constant_count);
// A stretch of a compute queue's ring.
void SubmitCompute(u32 pipe, const u32* words, u32 count);
// The game's call that handed over the buffers is about to return: the card is done with what
// writes the game's memory, and the writes of the command stream that were waiting for it
// (labels, interrupts) have happened.
void SubmitsDone();
// The game's call that hands over buffers starts (before its first SubmitGraphics/SubmitCompute).
void CallStarts(bool compute);

struct Counters {
    u64 graphics_submits;
    u64 compute_submits;
    u64 draws;
    u64 dispatches;
    u64 memory_writes;
    u64 interrupts;
    u64 flips;
    u64 unknown_packets;
};
Counters GetCounters();

} // namespace Gpu
