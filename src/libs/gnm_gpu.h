// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "base/types.h"

// The command reader (src/libs/gnm_gpu.cpp): reads the command buffers the game submits and does
// everything in them that a game can observe from the CPU: writes to memory (labels, fences,
// copies), end-of-pipe and release-memory interrupts, and flips. Draws and dispatches go to the
// renderer (src/gpu/renderer.h) with --gpu_view=1; without it they are only counted.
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
// The game's call that handed over the buffers is about to return. The writes of the command
// stream that wait for the card (labels, interrupts) are made by the "gpu deliverer" thread once
// the card is done (gpu_deliver_late), or here; with gpu_reader_thread this only leaves a note.
void SubmitsDone();
// The game's call that hands over buffers starts (before its first SubmitGraphics/SubmitCompute).
void CallStarts(bool compute);
// The compute ring's read pointer: `value` written to it once everything submitted before has been
// run (at once, or by the command reader with gpu_reader_thread).
void ReadPointerAfter(u32* pointer, u32 value);
// gpu_reader_thread: waits until the command reader has run every note left so far (before a
// compute queue is mapped or unmapped, whose ring and read pointer those notes use). Returns at
// once without the reader.
void DrainReader();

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
