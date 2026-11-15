// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "base/types.h"

// A DualSense (or DualSense Edge) connected by USB or Bluetooth, read directly as a HID device.
namespace Host::DualSense {

struct Reading {
    u32 buttons = 0; // the PS4's bits (libs/pad.cpp)
    u8 left_x = 0x80, left_y = 0x80, right_x = 0x80, right_y = 0x80;
    u8 l2 = 0, r2 = 0;
};

// The controller's latest state; false when none is connected. The first call starts a thread
// that looks for one every few seconds and reads its reports.
bool Read(Reading* out);
// The two motors (0 = off .. 0xFF): `large` the strong low one (left), `small` the light high one
// (right). Nothing happens without a DualSense.
void Rumble(u8 large, u8 small);

} // namespace Host::DualSense
