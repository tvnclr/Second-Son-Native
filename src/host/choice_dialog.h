// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <string>
#include <vector>

// A question to the player in a small window of its own, over the game's: a list to choose from
// and one or two buttons, answered with the mouse, the keyboard (arrows, Enter, Esc) or the
// controller (up and down, cross, circle). The PS4 draws its system dialogs over the game; the
// port asks in this window instead.
namespace Host::ChoiceDialog {

struct Question {
    std::wstring title;              // the window's title
    std::wstring text;               // what is asked (above the list)
    std::vector<std::wstring> items; // a list to choose from; empty: only the buttons
    size_t focus = 0;                // the item chosen when the window opens
    std::wstring yes = L"OK";        // the first button (cross, Enter)
    std::wstring no;                 // the second button (circle, Esc); empty: none
};

struct Answer {
    bool yes = false; // the first button; false: the second one, or the window was closed
    size_t item = 0;  // the item chosen, when there is a list
};

// Shows the question and waits for the answer (on a thread that may wait that long).
Answer Ask(const Question& question);

} // namespace Host::ChoiceDialog
