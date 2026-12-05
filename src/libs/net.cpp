// SPDX-License-Identifier: GPL-3.0-or-later
#include <bit>

#include "hle/hle.h"

namespace {

static_assert(std::endian::native == std::endian::little);

thread_local s32 tl_net_errno = 0;

// Returns this thread's network error cell. Socket calls are not implemented yet.
PS4_ABI s32* sceNetErrnoLoc() {
    return &tl_net_errno;
}
HLE_FUNCTION("libSceNet", "sceNetErrnoLoc", sceNetErrnoLoc);

// Converts a 16-bit host value to network byte order.
PS4_ABI u16 sceNetHtons(u16 value) {
    return static_cast<u16>((value << 8) | (value >> 8));
}
HLE_FUNCTION("libSceNet", "sceNetHtons", sceNetHtons);

// Converts a 16-bit network value to host byte order.
PS4_ABI u16 sceNetNtohs(u16 value) {
    return sceNetHtons(value);
}
HLE_FUNCTION("libSceNet", "sceNetNtohs", sceNetNtohs);

} // namespace
