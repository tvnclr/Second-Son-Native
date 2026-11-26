// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <string>

#include "base/types.h"

// The PC's speakers: the default output device of Windows, through WASAPI in shared mode, fed
// 48 kHz stereo float samples (Windows converts them to the device's own format). The caller keeps
// the pace (one buffer per its length in time); what does not fit in the device's buffer is
// dropped rather than waited for.
namespace Host::Sound {

// `frames` pairs of left/right samples. False when no device could be opened (logged once).
bool Play(const float* stereo, u32 frames);

// The last thirty seconds handed to Play, as a 16-bit WAV file (the moment report, F8). False when
// nothing was played yet or the file could not be written.
bool SaveRecent(const std::wstring& path);

} // namespace Host::Sound
