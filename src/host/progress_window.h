// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <string>

// A small window of its own over the game's that says how far a long piece of work is (the
// preparation of the graphics programs at the start, src/gpu/renderer.cpp): a line of text and a
// bar. The window's title is hidden in fullscreen, so the work is shown here; nothing is asked.
// Only when the game has a window.
namespace Host::ProgressWindow {

// Opens the window (its own thread draws it); does nothing when it is open or there is no game window.
void Open(const std::wstring& title);
// What the window shows: a line of text and how much of the work is done, from 0 to 1 (below 0:
// no bar). Any thread.
void Set(const std::wstring& text, double done);
// Closes the window and waits for its thread.
void Close();

} // namespace Host::ProgressWindow
