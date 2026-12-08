// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// A short notice over the game (src/host/notice.cpp): a small dark box with one or two lines of
// text at the top left of the game's window, gone after a moment. It never takes the focus, so the
// game keeps the keyboard and the controller; it also shows in fullscreen.
namespace Host::Notice {

// Shows `text` (lines split by \n) for `milliseconds`; a newer notice replaces the one shown. Any
// thread.
void Show(const wchar_t* text, unsigned milliseconds = 2500);

// A small notice in smaller letters at the top right of the game's window, under the FPS meter
// (the upscaler's state: "DLSS on", "DLSS off"). It never replaces a notice or a hint still shown.
// Any thread.
void ShowSmall(const wchar_t* text, unsigned milliseconds = 2500);

// A hint that stays until HideHint, at the bottom left of the game's window (the OPTIONS page's
// "F1 Keyboard controls"). A timed notice shown meanwhile replaces it. Any thread.
void ShowHint(const wchar_t* text);
void HideHint();

} // namespace Host::Notice
