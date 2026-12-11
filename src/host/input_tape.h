// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "host/gamepad.h"

// What the player did, kept and played again (owner, 26/11/2026: "grava meus inputs e repita").
// With --input_record=FILE every change of what the game is handed (the controller's state as
// Gamepad::Read gives it, and the mouse's turns of the camera) goes to FILE with its time. With
// --input_replay=FILE a run is handed that again instead of the hands: a test can then walk where
// the player walked, from the same save.
//
// Times are kept from the moment the game's own camera first runs (the end of the loading), so
// that a longer or shorter loading does not shift what follows; what came before that moment is
// played by the time since the start. The game is not deterministic: a replay ends up near where
// the player was, not exactly there, and drifts with length.
namespace Host::InputTape {

// Called by the game's controller read with the state it is about to use: kept when recording,
// replaced when replaying.
void Pass(Gamepad::State* state);
// The mouse turned the camera by this much (MouseCamera::AddMotion): kept when recording.
void NoteMouse(s32 dx, s32 dy);
// True while a replay is feeding the game (the hands are ignored).
bool Replaying();
// When the game's camera first ran in this run (milliseconds since the start; 0: not yet, or no tape):
// the moment the tape's times count from (proof_after_tape).
u64 CameraMs();

} // namespace Host::InputTape
