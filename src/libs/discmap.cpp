// SPDX-License-Identifier: GPL-3.0-or-later
#include "base/log.h"
#include "hle/hle.h"

// libSceDiscMap: the game's file library (libSceFios2) asks it whether a piece of a file is
// already on the hard disk or still has to come from the disc. Here the whole game is installed,
// so every request is "on the hard disk".
namespace Libs::DiscMap {
namespace {

// PS4 sceDiscMapIsRequestOnHDD(path, offset, length, out answer): 1 = on the hard disk.
PS4_ABI s32 sceDiscMapIsRequestOnHDD(const char* path, s64 offset, s64 length, s32* answer) {
    LOG_DEBUG("lib.discmap", "IsRequestOnHDD(%s, %#llx, %#llx)", path != nullptr ? path : "",
              static_cast<u64>(offset), static_cast<u64>(length));
    if (answer != nullptr) {
        *answer = 1;
    }
    return 0;
}

// A function without a known name (NID fJgP+wqifno), called with (path, offset, length, out
// flags, out value, out value). Zeros mean nothing special about the request.
PS4_ABI s32 DiscMapQuery(const char* path, s64 offset, s64 length, s32* flags, s32* value1,
                         s32* value2) {
    LOG_DEBUG("lib.discmap", "query fJgP+wqifno(%s, %#llx, %#llx)", path != nullptr ? path : "",
              static_cast<u64>(offset), static_cast<u64>(length));
    if (flags != nullptr) {
        *flags = 0;
    }
    if (value1 != nullptr) {
        *value1 = 0;
    }
    if (value2 != nullptr) {
        *value2 = 0;
    }
    return 0;
}

HLE_FUNCTION("libSceDiscMap", "sceDiscMapIsRequestOnHDD", sceDiscMapIsRequestOnHDD);
HLE_FUNCTION("libSceDiscMap", "nid:fJgP+wqifno", DiscMapQuery);

} // namespace
} // namespace Libs::DiscMap
