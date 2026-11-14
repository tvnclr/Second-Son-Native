// SPDX-License-Identifier: GPL-3.0-or-later
// Temporary toolchain check: replaced by the real entry point in milestone 1.
#include <cstdio>

#include "base/types.h"

static PS4_ABI u64 GuestStyle(u64 a, u64 b, u64 c, u64 d, u64 e, u64 f) {
    return a + 2 * b + 3 * c + 4 * d + 5 * e + 6 * f;
}

int main() {
    using Fn = PS4_ABI u64 (*)(u64, u64, u64, u64, u64, u64);
    volatile Fn fn = &GuestStyle;
    const u64 r = fn(1, 2, 3, 4, 5, 6);
    std::printf("sysv call result %llu (expected 91)\n", static_cast<unsigned long long>(r));
    return r == 91 ? 0 : 1;
}
