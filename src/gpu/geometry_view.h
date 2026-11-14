// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "base/types.h"

// The first picture of the game's world made by this project (src/gpu/geometry_view.cpp): every
// N-th frame (setting geometry_view=N) the draws of the scene's main geometry pass are followed,
// the game's own vertex programs are run on the CPU for every vertex (gpu/gcn_interp.h), and the
// resulting triangles are filled in by a small software rasteriser with plain shading: no
// textures, no materials, no lighting of the game. The picture goes to the window and, for the
// first geometry_save of them, to local\captures\geometry-<frame>.png.
//
// It exists to check the chain "command stream -> registers -> vertex program -> positions"
// against something a person can look at, before the real renderer is written.
namespace Gpu::GeometryView {

bool Enabled();
// One packet of the graphics command stream, in submission order.
void OnPacket(u32 header, const u32* body, u32 body_words);
// A frame ends.
void OnFlip();

} // namespace Gpu::GeometryView
