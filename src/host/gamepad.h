// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "base/types.h"

// What the player does with their hands, in the PS4 controller's terms: a DualSense (read
// directly, host/dualsense.h), the first Xbox-style controller Windows knows (XInput), and the
// keyboard and mouse while the program's window has the focus. All count at once.
//
// Keyboard: W A S D = left stick, arrow keys = right stick, Enter or Space = cross, Backspace =
// circle, R = square, F = triangle, Q / E = L1 / R1, Z / C = L2 / R2, Shift = L3, Ctrl = R3,
// I J K L = d-pad, Esc = options, Tab = touch pad click. Mouse (a click in the window takes it,
// Alt gives it back): movement = right stick, left button = R2, right button = L2.
namespace Host::Gamepad {

struct State {
    u32 buttons = 0; // the PS4's bits (libs/pad.cpp)
    u8 left_x = 0x80, left_y = 0x80, right_x = 0x80, right_y = 0x80;
    u8 l2 = 0, r2 = 0;
};

void Read(State* out);

} // namespace Host::Gamepad
