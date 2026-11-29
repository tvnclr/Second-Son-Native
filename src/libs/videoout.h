// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <atomic>

#include "base/types.h"

// The display side of the PS4 as the graphics driver sees it (src/libs/videoout.cpp).
namespace VideoOut {

inline constexpr u32 kMaxBuffers = 16;

// A display buffer the game registered: where its pixels are and what they look like.
struct Buffer {
    u64 address = 0;
    u32 pixel_format = 0;
    u32 tiling_mode = 0;
    u32 width = 0;
    u32 height = 0;
    u32 pitch = 0;
    s32 group = -1; // the set it was registered with; -1 = slot not in use
};

// Address of the 8-byte "this buffer is waiting to be shown" word of a buffer, or 0 for a bad
// handle or index. The graphics driver writes 1 there from the command stream when a frame that
// flips to the buffer has finished rendering; the flip clears it.
u64 BufferLabelAddress(s32 handle, u32 buffer_index);

// A flip was submitted together with command buffers. Returns 0 or a PS4 video-out error.
s32 QueueFlip(s32 handle, u32 buffer_index, u32 mode, s64 argument);
// Marks the oldest unfinished flip ready. The renderer can wait for its emulated scanout slot
// before presenting a capped flip. The rate-0 path always returns immediately.
void FlipReady(bool wait_for_presentation = false);
float OutputGamma();

// Shared with the cloth timing patch, which reads the aligned rate word on the animation workers.
const std::atomic<u32>& EffectiveFlipRate();

bool GetBuffer(u32 buffer_index, Buffer* out);

// Flips shown since the program started.
u64 FlipCount();

} // namespace VideoOut
