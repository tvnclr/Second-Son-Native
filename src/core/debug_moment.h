// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <cstddef>

#include "base/types.h"

namespace DebugMoment {

bool IsSupportedImage(const u8* file, size_t bytes);
void Install(bool supported);
bool Request();
void RendererFrame(u64 frame, size_t pipelines_pending, size_t textures_pending);
u64 TextureOwner(u64 address, u32 width, u32 height);

} // namespace DebugMoment
