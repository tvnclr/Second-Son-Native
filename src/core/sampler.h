// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "base/types.h"

// cpu_samples (test runs): many times a second, a look at where the thread that walks the game's
// commands is (its call stack); at the end of the run, the functions it was found in most are
// logged, with the time they take a frame.
namespace Sampler {

// Called by the walker's thread at every frame's end: the first call starts the looks (when
// cpu_samples asks for them), the others count frames.
void OnFrame();

} // namespace Sampler
