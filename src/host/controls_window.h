// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// The "Controles" window (F1 in the game's window): one row per PS4 control the keyboard and mouse
// drive, with the key or mouse button bound to it. Choosing a row (Enter, a click, or cross on the
// controller) waits for the next key or mouse button and binds it; Esc (or circle) cancels. Each
// change is put in use at once (Gamepad::SetBindings: the button icons follow) and kept in
// <user_dir>\controls.ini (Gamepad::SaveBindings). Like a ChoiceDialog window, it stands over the
// game's window on a thread of its own, and the game keeps running behind it.
namespace Host::ControlsWindow {

// Opens the window, or brings it to the front when it is open. `take_mouse_back`: the game's window
// held the mouse, and takes it again when this window closes.
void Open(bool take_mouse_back);
// Whether the window is open.
bool IsOpen();

} // namespace Host::ControlsWindow
