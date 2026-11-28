// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <string>

#include "base/types.h"

// How far a long piece of work is (the preparation of the graphics programs before the game's
// first frame, src/gpu/renderer.cpp), shown inside the game's own window: the game's name, a card
// with what is being done, a bar and the counts, in the launcher's colours (owner's company
// standard). Until 28/11/2026 it was a small window of its own over the game's. The presenter
// (host/presenter.cpp) draws it while it is open, and Paint draws the picture. Nothing is asked.
// Only when the game has a window.
namespace Host::ProgressWindow {

// Shows the screen in the game's window; does nothing when it is open or there is no game window.
// `title` is not shown (the screen says the game's name).
void Open(const std::wstring& title);
// What the screen shows: a line of text ("what is done: the counts") and how much of the work is
// done, from 0 to 1 (below 0: not known, a moving bar). Any thread.
void Set(const std::wstring& text, double done);
// Takes the screen away and waits until the presenter has stopped drawing it.
void Close();
// The screen is open (the presenter draws it).
bool Shown();
// The screen's picture at `width` x `height`, rows from the top, into `pixels` (4 bytes a pixel:
// blue, green, red, alpha; red first with `red_first`). The presenter's thread only.
void Paint(u32* pixels, u32 width, u32 height, bool red_first);

} // namespace Host::ProgressWindow
