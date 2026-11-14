// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <string>

#include "base/types.h"

namespace Png {

// Writes a picture as a PNG file: `pixels` are rows from the top, each pixel 0xAARRGGBB (alpha is
// dropped). The data is stored without compression: simple, and fine for pictures made to be
// looked at once.
bool Write(const std::wstring& path, const u32* pixels, u32 width, u32 height);

} // namespace Png
