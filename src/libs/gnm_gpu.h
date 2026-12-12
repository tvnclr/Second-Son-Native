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
// the card is done (gpu_deliver_late), or here.
void SubmitsDone();
// A guest free publishes a range without taking the command reader's lock.
void NotePictureRelease(u64 address, u64 bytes) noexcept;
// The game's call that hands over buffers starts (before its first SubmitGraphics/SubmitCompute).
void CallStarts(bool compute);
// The compute ring's read pointer: `value` written to it once everything submitted before has been
// walked (at once, or by the command reader thread with gpu_reader_thread).
void ReadPointerAfter(u32* pointer, u32 value);
// sceGnmSubmitDone (the game's thread). With gpu_reader_thread: waits until the command reader
// passed the previous sceGnmSubmitDone and the writes the stream asked for before it were made, so
// the game is never more than one SubmitDone ahead of the reader. Otherwise nothing.
void GameSubmitDone();
// The game's thread handed over a submission with a flip (gpu_overlap_log: the game's frame ends).
void GameFlipSubmitted();

// particle_timeline (test, 06/12/2026): the steps of the compute rings' work, each kept as the
// QueryPerformanceCounter time of its last happening; at the end of each particle wait A the times
// are read against the wait's start (a step inside the wait held the game up to that point).
enum class RingEvent : u32 {
    kDoorbell,        // the game hands over a stretch of a compute ring (SubmitCompute, its thread)
    kWalkStart,       // the walker has the reader's lock for that stretch
    kWalkEnd,         // and has walked it
    kLabelQueued,     // the walker reached a label of a compute ring (written now or later)
    kHanded,          // a batch with ring dispatches was handed over (renderer NoteSent)
    kSubmitted,       // such a batch went through vkQueueSubmit (the batch sender)
    kDelivererWoke,   // the gpu deliverer's wait for the card returned
    kDelivererLocked, // it has the reader's lock again
    kLabelWritten,    // a label of a compute ring was written into the game's memory
    kCount
};
bool RingTimelineOn();
// The stream being walked now: 0 drawing, 1 + pipe a compute ring, -1 none yet.
int StreamKind();
void NoteRingEvent(RingEvent event);
// The game's particle wait A ran from `begin` to `end` (QueryPerformanceCounter ticks).
void RingTimelineWait(s64 begin, s64 end);
// A batch with ring work ran on the card (gpu_times readings mapped to QueryPerformanceCounter ticks):
// the batch's first and last reading, the first ring reading and the end of the last ring stretch,
// and the card time of its ring stretches.
struct RingCardBatch {
    s64 batch_start = 0, ring_start = 0, ring_end = 0, batch_end = 0;
    double ring_ms = 0;
    u32 ahead = 0, ahead_older = 0; // batches on their way ahead of it when it was sent (all; from an earlier frame)
    u32 ahead_held = 0;             // of those, still in the port's sender then (not yet given to the driver)
};
void NoteRingCard(const RingCardBatch& batch);

// gpu_overlap_log: the places where the game's main thread waits for the GPU (linker.cpp patches).
enum class GameWait : u32 {
    kParticleA,   // 0x1695e0 inside 0x3edef0 (wait A; at the frame's start with particle_late_read)
    kParticleB,   // 0x1695e0 at the end of 0x3ee470 (wait B; 0x29cd56, and at the start with late read)
    kFrameLabel,  // the sleeps of the loop at eboot+0x1f2716 (the previous frame's end-of-pipe label)
    kFlipPending, // the sleeps of the loop at eboot+0x1f27f5 (flips not shown yet)
    kSubmitDone,  // GameSubmitDone
    kCount
};
// Adds time (QueryPerformanceCounter ticks) the game's thread stood blocked at `where`.
void NoteGameWait(GameWait where, u64 ticks);
// Whether the particle waits are timed by the overlap patch (not with particle_wait_log, which
// holds those call sites itself).
void SetParticleWaitsTimed(bool timed);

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
