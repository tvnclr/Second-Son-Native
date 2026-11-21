// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <string>
#include <vector>

#include "base/types.h"

namespace Png {

// Reads a picture file (PNG, or another format the Windows Imaging Component knows) into `rgba`:
// rows from the top, four bytes a pixel in the order red, green, blue, alpha (not premultiplied).
// False, with `error` saying why, when it cannot be read.
bool Read(const std::wstring& path, std::vector<u8>* rgba, u32* width, u32* height, std::string* error);

} // namespace Png
