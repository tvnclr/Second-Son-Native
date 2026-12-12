// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "base/types.h"

// The mouse turns the game's camera directly (mouse_camera, on by default), as in the owner's
// legacy build: a stick has a top speed, a mouse does not. The game's camera update ends with one
// store of the camera's pan and tilt (radians, 16 bytes at camera + 0x330: eboot.bin 0x14ebce,
// update 1.07); a short routine of ours runs in its place, adds the mouse's motion since the last
// update and keeps the tilt inside the game's own limits. The right stick keeps the game's feel.
namespace Host::MouseCamera {

// After the game's modules are loaded, before its entry: checks the code at the store and puts the
// routine in. Logs and stays off when the code is not the expected one.
void Install();

// The routine is in, and the camera has updated in the last moments (gameplay, not a menu).
bool Active();

// Mouse motion in pixels (counts), from the controller reads; added at the next camera update.
void AddMotion(s32 dx, s32 dy);
// Tests (pad_drift): turn the camera by this many radians, a part of a mouse count (a very slow pan).
void AddPan(float radians);

// - and = while playing: multiplies the speed; returns the new degrees per 100 counts.
float ScaleSpeed(float factor);
// The speed is multiplied by this from now on (the controls window's speeds; the controller read sets it).
void SetFactor(float factor);

} // namespace Host::MouseCamera
