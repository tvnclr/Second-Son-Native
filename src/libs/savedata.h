// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <string>

#include "base/types.h"

// What the rest of the program needs from the saves of libSceSaveData (libs/savedata.cpp).
namespace Libs::SaveData {

// What the system's lists show for a save of the running game: the texts the game stored with it
// (its param.sfo) and the time of its newest write.
struct Shown {
    bool exists = false;
    std::string title, sub_title, detail;
    u32 user_param = 0;
    s64 mtime = 0; // seconds since 1970
};
Shown Describe(const std::string& dir_name);

} // namespace Libs::SaveData
