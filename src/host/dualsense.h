// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "base/types.h"

// A Sony controller (DualSense, DualSense Edge or DualShock 4) connected by USB or Bluetooth, read
// directly as a HID device; or a controller in "Switch mode" (the Nintendo Switch Pro Controller's
// protocol: the Pro Controller itself and the Xbox-shaped controllers that have such a mode), which
// is how those hand over their motion sensor. A Switch-mode controller has no touch pad: Minus
// (and Capture) is its click.
namespace Host::DualSense {

struct Reading {
    u32 buttons = 0; // the PS4's bits (libs/pad.cpp)
    u8 left_x = 0x80, left_y = 0x80, right_x = 0x80, right_y = 0x80;
    u8 l2 = 0, r2 = 0;
    // The motion sensor, in the frame the PS4 hands the game (x right, y up, z towards the player):
    // where the controller points (a quaternion x, y, z, w from its own frame to the world's; the
    // identity is lying flat), the acceleration it feels in m/s² (gravity's reaction: +9.81 on y
    // when flat) and its turning speed in radians a second.
    bool motion = false;
    float orientation[4] = {0.0f, 0.0f, 0.0f, 1.0f};
    float acceleration[3] = {0.0f, 9.81f, 0.0f};
    float angular_velocity[3] = {};
    // Fingers on the touch pad (up to two): where, on the DualShock 4's grid the PS4 hands the game
    // (0..1919 across, 0..942 down), and the controller's number for each touch (a new one each time
    // a finger comes down: a swipe is the same number moving).
    struct Finger {
        u16 x = 0, y = 0;
        u8 id = 0;
    };
    u8 fingers = 0;
    Finger finger[2];
};

// The controller's latest state; false when none is connected. The first call starts a thread
// that looks for one every few seconds and reads its reports.
bool Read(Reading* out);
// The two motors (0 = off .. 0xFF): `large` the strong low one (left), `small` the light high one
// (right). Nothing happens without a controller.
void Rumble(u8 large, u8 small);
// The light bar's colour. Nothing happens without a controller.
void LightBar(u8 red, u8 green, u8 blue);

} // namespace Host::DualSense
