// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "base/types.h"

// Time as other libraries see it (the functions the game calls live in src/kernel/time.cpp).
namespace Kernel::Time {

// Microseconds on the guest process clock, as sceKernelGetProcessTime answers.
u64 ProcessTimeUs();

// Ticks per second of the processor's time-stamp counter, as sceKernelGetTscFrequency answers.
u64 TscFrequency();

} // namespace Kernel::Time
