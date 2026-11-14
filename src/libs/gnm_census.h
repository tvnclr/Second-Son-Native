// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "base/types.h"

// A census of what the game sends to the GPU (src/libs/gnm_census.cpp), switched on with the
// setting frame_census=N: every command stream is followed with a model of the GPU's registers
// until frame N has been submitted, then a report of that frame is written to
// local\captures\frame-N.txt and every distinct shader program seen so far is saved under
// local\captures\shaders\. Nothing of this goes into the repository: it is the game's data.
namespace Gpu::Census {

bool Enabled();
// One packet of a command stream, in submission order. `compute` = a compute queue's stream.
void OnPacket(bool compute, u32 header, const u32* body, u32 body_words);
// The stream reached a flip point: a frame ends here.
void OnFlip();

} // namespace Gpu::Census
