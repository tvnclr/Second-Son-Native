// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// A short notice over the game (src/host/notice.cpp): a small dark box with one or two lines of
// text near the top of the game's window, gone after a moment. It never takes the focus, so the
// game keeps the keyboard and the controller; it also shows in fullscreen.
namespace Host::Notice {

// Shows `text` (lines split by \n) for `milliseconds`; a newer notice replaces the one shown. Any
// thread.
void Show(const wchar_t* text, unsigned milliseconds = 2500);

// A hint that stays until HideHint, smaller and near the bottom of the game's window (the pause
// menu's "F1 Keyboard controls"). A timed notice shown meanwhile replaces it. Any thread.
void ShowHint(const wchar_t* text);
void HideHint();

} // namespace Host::Notice
