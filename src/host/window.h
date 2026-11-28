// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <string>

#include "base/types.h"

// The program's window. It lives on a thread of its own, which does nothing but answer Windows'
// messages, so the window stays responsive whatever the game's threads are doing.
namespace Host::Window {

struct Info {
    void* hwnd = nullptr;
    void* hinstance = nullptr;
    u32 width = 0; // of the drawable area, in pixels
    u32 height = 0;
};

// Creates and shows the window without taking the keyboard focus. `display` chooses the screen:
// 0 = the primary one, n = the n-th from the left. The window is centred there. Its title is the
// game's name and its icon the project's (assets\ssn.ico); its borders resize it and it can be
// maximised (the presenter fits the picture to it, keeping its shape).
bool Create(u32 display, u32 width, u32 height, Info* out, std::string* error);
// What the port is doing (reading the game's files, preparing effects...), for the log: the
// window's title stays the game's name (owner, 28/11/2026). Logged when what it says changes (the
// words before its first number), else at most every 5 seconds.
void SetTitle(const wchar_t* title);
// True once after each change of the window's drawable size (taken by whoever presents now).
bool TakeResized();
bool Minimized();
// The window is the one the keyboard types into.
bool Focused();
// The window (an HWND), or null before Create.
void* Handle();
// The mouse's movement since the last call, in its own counts, and its buttons (bit 0 left, 1
// right, 2 middle, 3 and 4 the side ones), while the window holds it (a click in the window takes
// it, Alt gives it back).
void TakeMouse(s32* dx, s32* dy, u32* buttons);
// Takes the mouse again, as a click would, once the window has the focus back (after the controls
// window, F1, closes over it).
void HoldMouseAgain();
// The wheel's turn since the last call, in Windows' units (120 = one notch, forward positive),
// whenever the window has the focus, the mouse held or not.
s32 TakeWheel();

} // namespace Host::Window
