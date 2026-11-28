// SPDX-License-Identifier: GPL-3.0-or-later
#include "host/controls_window.h"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cwchar>
#include <initializer_list>
#include <iterator>
#include <mutex>
#include <string>
#include <thread>

#include "base/log.h"
#include "base/types.h"
#include "host/gamepad.h"
#include "host/window.h"

namespace Host::ControlsWindow {
namespace {

using Gamepad::Binding;
using Gamepad::Bindings;
using Gamepad::Control;
using Gamepad::Input;

constexpr const char* kLog = "host.controls";
constexpr int kList = 101, kText = 102, kStatus = 103, kRestore = 104, kTitle = 105;
constexpr UINT_PTR kPadTimer = 1;
constexpr UINT kPadMilliseconds = 30;
// The controller's bits, as the PS4 numbers them (libs/pad.cpp, host/gamepad.cpp).
constexpr u32 kUp = 0x10, kDown = 0x40, kCircle = 0x2000, kCross = 0x4000;
// The layout, in pixels of the window's inside: a kicker and a title, the help text, the list, the
// status box and the two buttons, as the launcher's pages lay them out (launcher\...\Themes\Theme.xaml).
constexpr int kWidth = 720, kMargin = 24, kButtonWidth = 180, kButtonHeight = 36;
constexpr int kKickerTop = 20, kTitleTop = 44, kTitleHeight = 40, kTextTop = 88, kTextHeight = 40;
constexpr int kListTop = 140, kListHeight = 432, kStatusHeight = 62;
constexpr int kStatusTop = kListTop + kListHeight + 14, kButtonsTop = kStatusTop + kStatusHeight + 16;
constexpr int kHeight = kButtonsTop + kButtonHeight + 20;
// A row of the list, the group title above the first row of a group, and the columns of a row: the
// control's name from the left, its key (or a speed's bar) from kValueLeft.
constexpr int kRowHeight = 36, kHeaderHeight = 30, kNameLeft = 16, kNameWidth = 290, kValueLeft = 316;

// The launcher's colours (Theme.xaml): smoke-dark greys with Delsin's red-orange.
constexpr COLORREF kBg = RGB(0x0E, 0x0F, 0x12);
constexpr COLORREF kCard = RGB(0x19, 0x1C, 0x22);
constexpr COLORREF kCardHover = RGB(0x21, 0x25, 0x2C);
constexpr COLORREF kInput = RGB(0x1B, 0x1E, 0x24);
constexpr COLORREF kBorder = RGB(0x2B, 0x30, 0x38);
constexpr COLORREF kBorderHover = RGB(0x45, 0x4B, 0x55);
constexpr COLORREF kDivider = RGB(0x22, 0x26, 0x2D);
constexpr COLORREF kTextColour = RGB(0xEC, 0xED, 0xEF);
constexpr COLORREF kSubText = RGB(0x95, 0x9B, 0xA4);
constexpr COLORREF kFaint = RGB(0x6B, 0x71, 0x7A);
constexpr COLORREF kAccent = RGB(0xE0, 0x45, 0x2B);
constexpr COLORREF kAccentHover = RGB(0xF2, 0x5A, 0x3F);
constexpr COLORREF kAccentPressed = RGB(0xC2, 0x38, 0x20);
constexpr COLORREF kAccentSoft = RGB(0x41, 0x24, 0x24); // the accent at 20% over a card (AccentSoftBrush)
constexpr COLORREF kTrack = RGB(0x3A, 0x3F, 0x47);
constexpr COLORREF kWhite = RGB(0xFF, 0xFF, 0xFF);

// A row of the list: the first key or mouse button bound to `control`, or (`way` 0..3: up, left,
// down, right) one key of its four-key binding (the d-pad, the sticks).
struct Row {
    const wchar_t* name;
    Control control;
    int way = -1;
};

constexpr Row kRows[] = {
    {L"Cross (jump)", Control::kCross},
    {L"Circle (dodge / drop)", Control::kCircle},
    {L"Square (melee)", Control::kSquare},
    {L"Triangle (interact)", Control::kTriangle},
    {L"L1", Control::kL1},
    {L"R1", Control::kR1},
    {L"L2 (aim)", Control::kL2},
    {L"R2 (shoot)", Control::kR2},
    {L"L3", Control::kL3},
    {L"R3", Control::kR3},
    {L"Options", Control::kOptions},
    {L"Touch pad (middle)", Control::kTouchPad},
    {L"Touch pad (left half)", Control::kTouchPadLeft},
    {L"Touch pad (right half)", Control::kTouchPadRight},
    {L"D-pad up", Control::kDpad, 0},
    {L"D-pad down", Control::kDpad, 2},
    {L"D-pad left", Control::kDpad, 1},
    {L"D-pad right", Control::kDpad, 3},
    {L"Walk forward (left stick)", Control::kLeftStick, 0},
    {L"Walk back (left stick)", Control::kLeftStick, 2},
    {L"Walk left (left stick)", Control::kLeftStick, 1},
    {L"Walk right (left stick)", Control::kLeftStick, 3},
    {L"Look up (right stick)", Control::kRightStick, 0},
    {L"Look down (right stick)", Control::kRightStick, 2},
    {L"Look left (right stick)", Control::kRightStick, 1},
    {L"Look right (right stick)", Control::kRightStick, 3},
};
constexpr int kRowCount = static_cast<int>(std::size(kRows));

// The list starts with the speeds (Gamepad::Speeds), one item each; the rows of kRows follow.
constexpr const wchar_t* kSpeedRows[] = {
    L"Mouse speed (camera)",
    L"Mouse speed while aiming or spraying",
    L"Right stick speed when spraying",
    L"W A S D speed on the map",
};
constexpr int kSpeedCount = static_cast<int>(std::size(kSpeedRows));
constexpr int kItemCount = kSpeedCount + kRowCount;
constexpr u32 kPadLeft = 0x80, kPadRight = 0x20;

// The group titles of the list, over the first item of each group (the items keep their numbers).
static_assert(kRows[11].control == Control::kTouchPad && kRows[14].control == Control::kDpad &&
              kRows[18].control == Control::kLeftStick && kRows[22].control == Control::kRightStick);
const wchar_t* HeaderOf(int item) {
    switch (item) {
    case 0: return L"SPEEDS";
    case kSpeedCount: return L"BUTTONS";
    case kSpeedCount + 11: return L"TOUCH PAD";
    case kSpeedCount + 14: return L"D-PAD";
    case kSpeedCount + 18: return L"LEFT STICK";
    case kSpeedCount + 22: return L"RIGHT STICK";
    default: return nullptr;
    }
}

int ItemHeight(int item) {
    return kRowHeight + (HeaderOf(item) != nullptr ? kHeaderHeight : 0);
}

// The part of an item's rectangle that is its row (below the group title, when it has one).
RECT RowRect(RECT item_rect, int item) {
    if (HeaderOf(item) != nullptr) {
        item_rect.top += kHeaderHeight;
    }
    return item_rect;
}

// Where a speed row draws its bar (from 5 to 300 percent); the number goes to the right of it.
struct Bar {
    int left, right, middle;
};
Bar SpeedBar(const RECT& row) {
    return Bar{row.left + kValueLeft, row.right - 80, (row.top + row.bottom) / 2};
}

using List = std::array<Binding, Gamepad::kMostBindings>;

List& ListOf(Bindings& bindings, Control control) {
    return bindings[static_cast<u32>(control)];
}

const List& ListOf(const Bindings& bindings, Control control) {
    return bindings[static_cast<u32>(control)];
}

bool Single(const Binding& binding) {
    return binding.input == Input::kKey || binding.input == Input::kMouseButton;
}

// The place in `list` of its first key or mouse button, -1 none.
int FirstSingle(const List& list) {
    for (int at = 0; at < static_cast<int>(list.size()) && list[at].input != Input::kNone; ++at) {
        if (Single(list[at])) {
            return at;
        }
    }
    return -1;
}

// The place in `list` of its first four-key binding, -1 none.
int FourKeysAt(const List& list) {
    for (int at = 0; at < static_cast<int>(list.size()) && list[at].input != Input::kNone; ++at) {
        if (list[at].input == Input::kKeys) {
            return at;
        }
    }
    return -1;
}

// What a row holds: a key or a mouse button, or nothing (kNone).
Binding RowInput(const Bindings& bindings, const Row& row) {
    const List& list = ListOf(bindings, row.control);
    if (row.way < 0) {
        const int at = FirstSingle(list);
        return at < 0 ? Binding{} : list[at];
    }
    const int at = FourKeysAt(list);
    if (at < 0 || list[at].code[row.way] == 0) {
        return Binding{};
    }
    return Binding{Input::kKey, {list[at].code[row.way]}};
}

void RemoveAt(List& list, int at) {
    for (int i = at; i + 1 < static_cast<int>(list.size()); ++i) {
        list[i] = list[i + 1];
    }
    list.back() = Binding{};
}

// Puts `input` (a key, a mouse button, or nothing) in a row's place. A row of four keys takes only a
// key (the caller refuses a mouse button there; nothing is left in its place).
void SetRowInput(Bindings& bindings, const Row& row, const Binding& input) {
    List& list = ListOf(bindings, row.control);
    if (row.way >= 0) {
        int at = FourKeysAt(list);
        if (at < 0) {
            at = static_cast<int>(list.size()) - 1;
            for (int i = 0; i < static_cast<int>(list.size()); ++i) {
                if (list[i].input == Input::kNone) {
                    at = i;
                    break;
                }
            }
            list[at] = Binding{Input::kKeys, {}};
        }
        list[at].code[row.way] = input.input == Input::kKey ? input.code[0] : 0;
        return;
    }
    const int at = FirstSingle(list);
    if (input.input == Input::kNone) {
        if (at >= 0) {
            RemoveAt(list, at);
        }
        return;
    }
    if (at >= 0) {
        list[at] = input;
        return;
    }
    // None yet: it goes first (the binding the icon shows), the others after it.
    for (int i = static_cast<int>(list.size()) - 1; i > 0; --i) {
        list[i] = list[i - 1];
    }
    list[0] = input;
}

// A place where a key or mouse button is bound: a single binding (way -1), or one way of four keys.
struct Use {
    Control control;
    int at;
    int way;
};

bool FindUse(const Bindings& bindings, const Binding& input, Use* out) {
    for (u32 c = 0; c < Gamepad::kControls; ++c) {
        const List& list = bindings[c];
        for (int at = 0; at < static_cast<int>(list.size()) && list[at].input != Input::kNone; ++at) {
            const Binding& binding = list[at];
            if (Single(binding) && binding.input == input.input && binding.code[0] == input.code[0]) {
                *out = Use{static_cast<Control>(c), at, -1};
                return true;
            }
            if (binding.input == Input::kKeys && input.input == Input::kKey) {
                for (int way = 0; way < 4; ++way) {
                    if (binding.code[way] == input.code[0]) {
                        *out = Use{static_cast<Control>(c), at, way};
                        return true;
                    }
                }
            }
        }
    }
    return false;
}

// The row whose binding `use` is, -1 when it is an extra one (numpad 2 as cross besides Space).
int RowOfUse(const Bindings& bindings, const Use& use) {
    const List& list = ListOf(bindings, use.control);
    for (int r = 0; r < kRowCount; ++r) {
        const Row& row = kRows[r];
        if (row.control != use.control || row.way != use.way) {
            continue;
        }
        if (use.way < 0 ? FirstSingle(list) == use.at : FourKeysAt(list) == use.at) {
            return r;
        }
    }
    return -1;
}

void RemoveUse(Bindings& bindings, const Use& use) {
    List& list = ListOf(bindings, use.control);
    if (use.way < 0) {
        RemoveAt(list, use.at);
    } else {
        list[use.at].code[use.way] = 0;
    }
}

std::wstring ControlName(Control control) {
    switch (control) {
    case Control::kDpad: return L"the d-pad";
    case Control::kLeftStick: return L"the left stick";
    case Control::kRightStick: return L"the right stick";
    default: break;
    }
    for (const Row& row : kRows) {
        if (row.control == control && row.way < 0) {
            return row.name;
        }
    }
    return L"another control";
}

// A key as written on the keyboard.
std::wstring KeyName(u8 key) {
    if ((key >= 'A' && key <= 'Z') || (key >= '0' && key <= '9')) {
        return std::wstring(1, static_cast<wchar_t>(key));
    }
    if (key >= VK_F1 && key <= VK_F24) {
        return L"F" + std::to_wstring(key - VK_F1 + 1);
    }
    if (key >= VK_NUMPAD0 && key <= VK_NUMPAD9) {
        return L"Num " + std::to_wstring(key - VK_NUMPAD0);
    }
    static constexpr struct {
        u8 key;
        const wchar_t* name;
    } kNames[] = {{VK_SPACE, L"Space"},
                  {VK_RETURN, L"Enter"},
                  {VK_ESCAPE, L"Esc"},
                  {VK_TAB, L"Tab"},
                  {VK_BACK, L"Backspace"},
                  {VK_CAPITAL, L"Caps Lock"},
                  {VK_SHIFT, L"Shift"},
                  {VK_LSHIFT, L"Left Shift"},
                  {VK_RSHIFT, L"Right Shift"},
                  {VK_CONTROL, L"Ctrl"},
                  {VK_LCONTROL, L"Left Ctrl"},
                  {VK_RCONTROL, L"Right Ctrl"},
                  {VK_MENU, L"Alt"},
                  {VK_LMENU, L"Left Alt"},
                  {VK_RMENU, L"Right Alt"},
                  {VK_LWIN, L"Windows"},
                  {VK_RWIN, L"Windows"},
                  {VK_APPS, L"Menu"},
                  {VK_INSERT, L"Insert"},
                  {VK_DELETE, L"Delete"},
                  {VK_HOME, L"Home"},
                  {VK_END, L"End"},
                  {VK_PRIOR, L"Page Up"},
                  {VK_NEXT, L"Page Down"},
                  {VK_UP, L"Up arrow"},
                  {VK_DOWN, L"Down arrow"},
                  {VK_LEFT, L"Left arrow"},
                  {VK_RIGHT, L"Right arrow"},
                  {VK_NUMLOCK, L"Num Lock"},
                  {VK_SCROLL, L"Scroll Lock"},
                  {VK_PAUSE, L"Pause"},
                  {VK_ADD, L"Num +"},
                  {VK_SUBTRACT, L"Num -"},
                  {VK_MULTIPLY, L"Num *"},
                  {VK_DIVIDE, L"Num /"},
                  {VK_DECIMAL, L"Num ,"},
                  {VK_SEPARATOR, L"Num ."}};
    for (const auto& n : kNames) {
        if (n.key == key) {
            return n.name;
        }
    }
    // Punctuation: the character the key prints on the player's own layout (the top bit marks a
    // dead key, such as the accents of a Brazilian keyboard).
    const UINT printed = MapVirtualKeyW(key, MAPVK_VK_TO_CHAR) & 0xFFFF;
    if (printed > L' ') {
        wchar_t text[2] = {static_cast<wchar_t>(printed), 0};
        CharUpperW(text);
        return text;
    }
    wchar_t text[16];
    swprintf(text, std::size(text), L"Key %02X", key);
    return text;
}

std::wstring InputName(const Binding& binding) {
    if (binding.input == Input::kKey) {
        return KeyName(binding.code[0]);
    }
    static constexpr const wchar_t* kMouseNames[] = {
        L"Left mouse button", L"Right mouse button", L"Middle mouse button", L"Mouse button 4",
        L"Mouse button 5",    L"Mouse wheel up",     L"Mouse wheel down"};
    if (binding.input == Input::kMouseButton && binding.code[0] < std::size(kMouseNames)) {
        return kMouseNames[binding.code[0]];
    }
    return L"(none)";
}

// The second column of a row: its key or mouse button (`*main`, drawn as a key cap), and the extra
// ones the control has (the return value; empty: none).
std::wstring RowText(const Bindings& bindings, const Row& row, std::wstring* main_name) {
    const List& list = ListOf(bindings, row.control);
    const Binding main = RowInput(bindings, row);
    *main_name = InputName(main);
    std::wstring extras;
    if (row.way < 0) {
        const int first = FirstSingle(list);
        for (int at = 0; at < static_cast<int>(list.size()) && list[at].input != Input::kNone; ++at) {
            if (at != first && Single(list[at])) {
                extras += (extras.empty() ? L"" : L", ") + InputName(list[at]);
            }
        }
    } else {
        for (const Binding& binding : list) {
            extras = binding.input == Input::kMouseMove ? L"the mouse" : extras;
        }
    }
    return extras.empty() ? extras : L"also " + extras;
}

// Why the port keeps a key for itself, or null when it may be bound.
const wchar_t* Reserved(u8 key) {
    switch (key) {
    case VK_OEM_MINUS:
    case VK_OEM_PLUS: return L"it changes the mouse speed";
    case 'Z':
    case 'X': return L"it is the motion sensor (spray can)";
    case 'T': return L"it is the finger resting on the touch pad";
    case VK_F9: return L"it is the picture search";
    case VK_F1: return L"it opens this window";
    case VK_MENU:
    case VK_LMENU:
    case VK_RMENU:
    case VK_LWIN:
    case VK_RWIN: return L"it is kept for Windows";
    default: return nullptr;
    }
}

// The key of a WM_KEYDOWN, with the left and right Shift, Ctrl and Alt told apart (Windows gives
// both the same code there; Gamepad::Read reads each side's own).
u8 KeyOf(WPARAM w, LPARAM l) {
    UINT key = static_cast<UINT>(w) & 0xFF;
    const UINT scan = (static_cast<UINT>(l) >> 16) & 0xFF;
    const bool extended = (l & (1 << 24)) != 0;
    if (key == VK_SHIFT) {
        key = MapVirtualKeyW(scan, MAPVK_VSC_TO_VK_EX) == VK_RSHIFT ? VK_RSHIFT : VK_LSHIFT;
    } else if (key == VK_CONTROL) {
        key = extended ? VK_RCONTROL : VK_LCONTROL;
    } else if (key == VK_MENU) {
        key = extended ? VK_RMENU : VK_LMENU;
    }
    return static_cast<u8>(key);
}

// The mouse button of a button-down message, as a binding; false for any other message.
bool MouseOf(const MSG& message, Binding* out) {
    u8 button = 0;
    switch (message.message) {
    case WM_LBUTTONDOWN:
    case WM_LBUTTONDBLCLK: button = Gamepad::kMouseLeft; break;
    case WM_RBUTTONDOWN:
    case WM_RBUTTONDBLCLK: button = Gamepad::kMouseRight; break;
    case WM_MBUTTONDOWN:
    case WM_MBUTTONDBLCLK: button = Gamepad::kMouseMiddle; break;
    case WM_XBUTTONDOWN:
    case WM_XBUTTONDBLCLK: button = HIWORD(message.wParam) == XBUTTON1 ? Gamepad::kMouse4 : Gamepad::kMouse5; break;
    default: return false;
    }
    *out = Binding{Input::kMouseButton, {button}};
    return true;
}

struct Dialog {
    Bindings bindings;
    bool done = false;
    HWND window = nullptr, list = nullptr, status = nullptr, restore = nullptr, close = nullptr, title = nullptr;
    // The launcher's fonts: Bahnschrift for the titles, Segoe UI (Variable) for the text, the icon
    // font for the status box's sign.
    HFONT font = nullptr, small_font = nullptr, strong_font = nullptr, title_font = nullptr, header_font = nullptr,
          kicker_font = nullptr, icon_font = nullptr;
    HBRUSH background = nullptr, card = nullptr; // for the list's and the texts' backgrounds
    HWND hot = nullptr;                          // the button under the mouse
    WNDPROC button_procedure = nullptr;          // the buttons' own, under ButtonProcedure
    int waiting = -1;          // the row waiting for its new key, -1 none
    ULONGLONG mouse_from = 0;  // a wait started by a click: mouse buttons count from then (not the double click)
    int place = 0;             // where the controller is: 0 the list, 1 Restore defaults, 2 Close
    // As in ChoiceDialog: the controller's buttons at the last look (all at first, so that a press
    // has to start while the window is open), and the keys pressed while it is open (the F1 that
    // opened it repeats here unseen).
    u32 buttons_before = ~0u;
    bool key_down_here[256] = {};
};

std::atomic<bool> g_open{false};
std::atomic<HWND> g_window{nullptr};
std::mutex g_open_lock;

void Say(Dialog& d, const std::wstring& text) {
    SetWindowTextW(d.status, text.c_str());
}

int Selected(const Dialog& d) {
    const LRESULT at = SendMessageW(d.list, LB_GETCURSEL, 0, 0);
    return at == LB_ERR ? 0 : static_cast<int>(at);
}

// Puts the bindings in use at once (the button icons follow) and keeps them for the next start.
void Apply(Dialog& d) {
    Gamepad::SetBindings(d.bindings);
    Gamepad::SaveBindings(d.bindings);
    InvalidateRect(d.list, nullptr, TRUE);
}

void Finish(Dialog& d) {
    if (d.done) {
        return;
    }
    d.done = true;
    KillTimer(d.window, kPadTimer);
    DestroyWindow(d.window);
}

// Changes the speed of a speed item by `steps` of five percent, at once.
void ChangeSpeed(Dialog& d, int item, int steps) {
    if (item < 0 || item >= kSpeedCount || steps == 0) {
        return;
    }
    Gamepad::Speeds speeds = Gamepad::CurrentSpeeds();
    u32* const values[] = {&speeds.mouse, &speeds.mouse_aim, &speeds.spray_stick, &speeds.map_keys};
    const int value = static_cast<int>(*values[item]) + 5 * steps;
    *values[item] = static_cast<u32>(std::clamp(value, static_cast<int>(Gamepad::kSpeedLowest),
                                                static_cast<int>(Gamepad::kSpeedHighest)));
    Gamepad::SetSpeeds(speeds);
    SetWindowTextW(d.status, L"Speeds work at once. Left and right change them (or a click on either half of the bar).");
    InvalidateRect(d.list, nullptr, TRUE);
}

// `row`: of kRows (the list item less the speeds before it).
void StartWaiting(Dialog& d, int row, bool by_mouse) {
    if (row < 0 || row >= kRowCount) {
        return;
    }
    d.waiting = row;
    d.mouse_from = GetTickCount64() + (by_mouse ? GetDoubleClickTime() : 0);
    SendMessageW(d.list, LB_SETCURSEL, static_cast<WPARAM>(row + kSpeedCount), 0);
    Say(d, std::wstring(L"Press the new key or mouse button for ") + kRows[row].name +
               L". Esc (or circle) cancels.");
    InvalidateRect(d.list, nullptr, TRUE);
}

void StopWaiting(Dialog& d) {
    d.waiting = -1;
    InvalidateRect(d.list, nullptr, TRUE);
}

// Binds `input` to a row. A key or button another row has is swapped with it (that row gets this
// row's old one); an extra binding of it (numpad 2 as cross, M as Options) is only taken away.
void Bind(Dialog& d, int self, const Binding& input) {
    const Row& row = kRows[self];
    const Binding old = RowInput(d.bindings, row);
    const std::wstring name = InputName(input);
    if (old.input == input.input && old.code[0] == input.code[0]) {
        Say(d, std::wstring(row.name) + L" is already " + name + L".");
        return;
    }
    std::wstring said = std::wstring(row.name) + L" is now " + name + L".";
    bool swapped = false;
    Use use;
    for (int guard = 0; guard < 64 && FindUse(d.bindings, input, &use); ++guard) {
        const int other = RowOfUse(d.bindings, use);
        if (other >= 0 && other != self && !swapped) {
            swapped = true;
            SetRowInput(d.bindings, kRows[other], old);
            const Binding now = RowInput(d.bindings, kRows[other]);
            said += L" " + name + L" was on " + kRows[other].name +
                    (now.input == Input::kNone ? std::wstring(L", which now has no key.")
                                               : L", which now has " + InputName(now) + L".");
        } else {
            RemoveUse(d.bindings, use);
            if (use.control != row.control) {
                said += L" " + name + L" is no longer " + ControlName(use.control) + L".";
            }
        }
    }
    SetRowInput(d.bindings, row, input);
    Apply(d);
    Say(d, said);
    LOG_INFO(kLog, "row %d (control %u) bound to %s %u%s", self, static_cast<u32>(row.control),
             input.input == Input::kKey ? "key" : "mouse button", input.code[0], swapped ? ", swapped" : "");
}

// The key or mouse button pressed while a row waits: refused (the port's own keys, a mouse button
// for a row of four keys; the row keeps waiting) or bound.
void Caught(Dialog& d, const Binding& input) {
    const int row = d.waiting;
    if (input.input == Input::kKey) {
        if (const wchar_t* why = Reserved(input.code[0])) {
            Say(d, KeyName(input.code[0]) + L" can't be used: " + why + L". Press another; Esc cancels.");
            return;
        }
    } else if (kRows[row].way >= 0) {
        Say(d, L"The d-pad and the sticks only take keys. Press a key; Esc cancels.");
        return;
    }
    StopWaiting(d);
    Bind(d, row, input);
}

void Restore(Dialog& d) {
    StopWaiting(d);
    d.bindings = Gamepad::DefaultBindings();
    Gamepad::SetSpeeds(Gamepad::Speeds{});
    Apply(d);
    Say(d, L"The default keys and speeds are back.");
    LOG_INFO(kLog, "default bindings restored");
}

void SetPlace(Dialog& d, int place) {
    d.place = place;
    if (GetForegroundWindow() == d.window) {
        SetFocus(place == 0 ? d.list : place == 1 ? d.restore : d.close);
    }
}

// The controller: up and down (or the left stick) move through the list and on to the buttons,
// cross chooses (a row: waits for its key), circle cancels a wait or closes the window.
void LookAtPad(Dialog& d) {
    Gamepad::State pad;
    Gamepad::Read(&pad);
    u32 buttons = pad.buttons;
    buttons |= pad.left_y < 0x40 ? kUp : 0;
    buttons |= pad.left_y > 0xC0 ? kDown : 0;
    buttons |= pad.left_x < 0x40 ? kPadLeft : 0;
    buttons |= pad.left_x > 0xC0 ? kPadRight : 0;
    const u32 pressed = buttons & ~d.buttons_before;
    d.buttons_before = buttons;
    const HWND focus = GetFocus(); // in step with the keyboard and the mouse (Tab, a click)
    d.place = focus == d.list ? 0 : focus == d.restore ? 1 : focus == d.close ? 2 : d.place;
    if (d.waiting >= 0) {
        if ((pressed & kCircle) != 0) {
            StopWaiting(d);
            Say(d, L"Nothing changed.");
        }
        return;
    }
    if ((pressed & kCircle) != 0) {
        Finish(d);
    } else if ((pressed & (kPadLeft | kPadRight)) != 0 && d.place == 0) {
        ChangeSpeed(d, Selected(d), (pressed & kPadRight) != 0 ? 1 : -1);
    } else if ((pressed & kCross) != 0) {
        if (d.place == 0) {
            StartWaiting(d, Selected(d) - kSpeedCount, false);
        } else if (d.place == 1) {
            Restore(d);
        } else {
            Finish(d);
        }
    } else if ((pressed & (kUp | kDown)) != 0) {
        const bool down = (pressed & kDown) != 0;
        if (d.place == 0) {
            const int at = Selected(d);
            if (down && at >= kItemCount - 1) {
                SetPlace(d, 1);
            } else {
                const int next = at + (down ? 1 : -1);
                SendMessageW(d.list, LB_SETCURSEL, static_cast<WPARAM>(next < 0 ? 0 : next), 0);
            }
        } else if (d.place == 1) {
            SetPlace(d, down ? 2 : 0);
        } else if (!down) {
            SetPlace(d, 1);
        }
    }
}

// ---- The look: flat fills and rounded boxes with GDI's stock DC brush and pen ----

void Fill(HDC dc, const RECT& area, COLORREF colour) {
    SetDCBrushColor(dc, colour);
    FillRect(dc, &area, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
}

// A box with rounded corners (`radius`), filled with `fill` and edged with `edge`.
void RoundBox(HDC dc, const RECT& area, int radius, COLORREF fill, COLORREF edge) {
    const HGDIOBJ brush_before = SelectObject(dc, GetStockObject(DC_BRUSH));
    const HGDIOBJ pen_before = SelectObject(dc, GetStockObject(DC_PEN));
    SetDCBrushColor(dc, fill);
    SetDCPenColor(dc, edge);
    RoundRect(dc, area.left, area.top, area.right, area.bottom, 2 * radius, 2 * radius);
    SelectObject(dc, pen_before);
    SelectObject(dc, brush_before);
}

void Write(HDC dc, HFONT font, COLORREF colour, const std::wstring& text, RECT area, UINT format) {
    const HGDIOBJ font_before = SelectObject(dc, font);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, colour);
    DrawTextW(dc, text.c_str(), -1, &area, format | DT_NOPREFIX);
    SelectObject(dc, font_before);
}

int TextWidth(HDC dc, HFONT font, const std::wstring& text) {
    const HGDIOBJ font_before = SelectObject(dc, font);
    SIZE size{};
    GetTextExtentPoint32W(dc, text.c_str(), static_cast<int>(text.size()), &size);
    SelectObject(dc, font_before);
    return size.cx;
}

// One item of the list, as the launcher draws a settings line: the group's title in the accent
// colour over the first row of a group; a row with its name on the left and its key as a key cap
// (or a speed's bar) on the right, a thin line under it, and a card for the chosen row, with an
// accent edge while the list has the keyboard or while the row waits for its key.
void DrawRow(const Dialog& d, const DRAWITEMSTRUCT& item) {
    if (item.itemID >= static_cast<UINT>(kItemCount)) {
        return;
    }
    const int number = static_cast<int>(item.itemID);
    const bool speed = number < kSpeedCount;
    const int row_number = number - kSpeedCount;
    const bool selected = (item.itemState & ODS_SELECTED) != 0;
    const bool waiting = !speed && d.waiting == row_number;
    const HDC dc = item.hDC;
    constexpr UINT kLine = DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS;
    Fill(dc, item.rcItem, kBg);
    if (const wchar_t* header = HeaderOf(number)) {
        const RECT place{item.rcItem.left + kNameLeft - 2, item.rcItem.top, item.rcItem.right - kNameLeft,
                         item.rcItem.top + kHeaderHeight - 6};
        Write(dc, d.header_font, kAccent, header, place, DT_SINGLELINE | DT_BOTTOM);
    }
    const RECT row = RowRect(item.rcItem, number);
    if (selected || waiting) {
        const bool edge = waiting || (item.itemState & ODS_FOCUS) != 0;
        RoundBox(dc, RECT{row.left + 1, row.top + 1, row.right - 1, row.bottom - 1}, 8, kCard,
                 edge ? kAccent : kBorder);
    } else {
        Fill(dc, RECT{row.left + kNameLeft - 4, row.bottom - 1, row.right - kNameLeft + 4, row.bottom}, kDivider);
    }
    const RECT name{row.left + kNameLeft, row.top, row.left + kNameLeft + kNameWidth, row.bottom};
    Write(dc, d.font, kTextColour, speed ? kSpeedRows[number] : kRows[row_number].name, name, kLine);
    if (speed) { // a bar from 5 to 300 percent with a mark at 100, and the number
        const Gamepad::Speeds speeds = Gamepad::CurrentSpeeds();
        const u32 values[] = {speeds.mouse, speeds.mouse_aim, speeds.spray_stick, speeds.map_keys};
        const int value = static_cast<int>(values[number]);
        const Bar bar = SpeedBar(row);
        const int width = bar.right - bar.left, highest = static_cast<int>(Gamepad::kSpeedHighest);
        const int at = bar.left + width * value / highest, mark = bar.left + width * 100 / highest;
        RoundBox(dc, RECT{bar.left, bar.middle - 2, bar.right, bar.middle + 2}, 2, kTrack, kTrack);
        RoundBox(dc, RECT{bar.left, bar.middle - 2, at, bar.middle + 2}, 2, kAccent, kAccent);
        Fill(dc, RECT{mark - 1, bar.middle - 8, mark + 1, bar.middle + 8}, selected ? kSubText : kFaint);
        const HGDIOBJ brush_before = SelectObject(dc, GetStockObject(DC_BRUSH));
        const HGDIOBJ pen_before = SelectObject(dc, GetStockObject(DC_PEN));
        SetDCBrushColor(dc, selected ? kWhite : kTextColour);
        SetDCPenColor(dc, selected ? kWhite : kTextColour);
        Ellipse(dc, at - 7, bar.middle - 7, at + 8, bar.middle + 8);
        SelectObject(dc, pen_before);
        SelectObject(dc, brush_before);
        const RECT text{bar.right + 8, row.top, row.right - kNameLeft, row.bottom};
        Write(dc, d.strong_font, selected ? kTextColour : kSubText, std::to_wstring(value) + L"%", text,
              kLine | DT_RIGHT);
        return;
    }
    // The key cap: the key or mouse button, or "press the new key" while the row waits for it.
    std::wstring main;
    const std::wstring extras = RowText(d.bindings, kRows[row_number], &main);
    const bool none = RowInput(d.bindings, kRows[row_number]).input == Input::kNone;
    const std::wstring cap = waiting ? std::wstring(L"press the new key…") : main;
    const int right = static_cast<int>(row.right) - kNameLeft;
    const int cap_width =
        std::min(TextWidth(dc, d.strong_font, cap) + 26, right - static_cast<int>(row.left) - kValueLeft);
    const int middle = (row.top + row.bottom) / 2;
    const RECT box{row.left + kValueLeft, middle - 13, row.left + kValueLeft + cap_width, middle + 13};
    RoundBox(dc, box, 6, waiting ? kAccentSoft : kInput, waiting ? kAccent : kBorder);
    Write(dc, d.strong_font, waiting ? kAccentHover : none ? kFaint : kTextColour, cap,
          RECT{box.left + 12, box.top, box.right - 12, box.bottom}, kLine | DT_CENTER);
    if (!waiting && !extras.empty() && box.right + 12 < right) {
        Write(dc, d.small_font, kSubText, extras, RECT{box.right + 12, row.top, right, row.bottom}, kLine);
    }
}

// The two buttons as the launcher's: "Restore defaults" a plain one (an accent edge while it has the
// keyboard), "Close" the accent one (a light edge then).
void DrawButton(const Dialog& d, const DRAWITEMSTRUCT& item) {
    const bool accent = item.CtlID == IDCANCEL;
    const bool pressed = (item.itemState & ODS_SELECTED) != 0;
    const bool focused = (item.itemState & ODS_FOCUS) != 0;
    const bool hot = d.hot == item.hwndItem;
    const HDC dc = item.hDC;
    Fill(dc, item.rcItem, kBg);
    COLORREF fill = pressed ? kCard : hot ? kCardHover : kInput;
    COLORREF edge = focused ? kAccent : hot ? kBorderHover : kBorder;
    if (accent) {
        fill = pressed ? kAccentPressed : hot ? kAccentHover : kAccent;
        edge = focused ? kTextColour : fill;
    }
    RoundBox(dc, item.rcItem, 6, fill, edge);
    wchar_t text[64] = {};
    GetWindowTextW(item.hwndItem, text, static_cast<int>(std::size(text)));
    Write(dc, d.font, accent ? kWhite : kTextColour, text, item.rcItem, DT_SINGLELINE | DT_VCENTER | DT_CENTER);
}

// What the window paints around its controls: the kicker over the title, and the status box with
// its sign (the launcher's InfoBox).
void PaintFrame(const Dialog& d, HDC dc) {
    const std::wstring game = L"SECOND SON";
    const int game_width = TextWidth(dc, d.header_font, game);
    const RECT kicker{kMargin, kKickerTop, kWidth - kMargin, kKickerTop + 20};
    Write(dc, d.header_font, kTextColour, game, kicker, DT_SINGLELINE | DT_VCENTER);
    Write(dc, d.kicker_font, kSubText, L"  /  CONTROLS",
          RECT{kicker.left + game_width, kicker.top, kicker.right, kicker.bottom}, DT_SINGLELINE | DT_VCENTER);
    const RECT box{kMargin, kStatusTop, kWidth - kMargin, kStatusTop + kStatusHeight};
    RoundBox(dc, box, 8, kCard, kBorder);
    Write(dc, d.icon_font, kSubText, L"\xE946", RECT{box.left + 16, box.top, box.left + 40, box.bottom},
          DT_SINGLELINE | DT_VCENTER);
}

// A button under the mouse is drawn lighter: the button's own procedure, with the mouse's coming
// and going noted.
LRESULT CALLBACK ButtonProcedure(HWND button, UINT message, WPARAM w, LPARAM l) {
    Dialog* d = reinterpret_cast<Dialog*>(GetWindowLongPtrW(GetParent(button), GWLP_USERDATA));
    if (d == nullptr || d->button_procedure == nullptr) {
        return DefWindowProcW(button, message, w, l);
    }
    if (message == WM_MOUSEMOVE && d->hot != button) {
        const HWND before = d->hot;
        d->hot = button;
        TRACKMOUSEEVENT track{sizeof(track), TME_LEAVE, button, 0};
        TrackMouseEvent(&track);
        InvalidateRect(button, nullptr, FALSE);
        if (before != nullptr) {
            InvalidateRect(before, nullptr, FALSE);
        }
    } else if (message == WM_MOUSELEAVE && d->hot == button) {
        d->hot = nullptr;
        InvalidateRect(button, nullptr, FALSE);
    }
    return CallWindowProcW(d->button_procedure, button, message, w, l);
}

LRESULT CALLBACK Procedure(HWND window, UINT message, WPARAM w, LPARAM l) {
    Dialog* d = reinterpret_cast<Dialog*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    switch (message) {
    case WM_MEASUREITEM: {
        auto* measure = reinterpret_cast<MEASUREITEMSTRUCT*>(l);
        measure->itemHeight = static_cast<UINT>(ItemHeight(static_cast<int>(measure->itemID)));
        return TRUE;
    }
    case WM_DRAWITEM:
        if (d != nullptr && w == kList) {
            DrawRow(*d, *reinterpret_cast<const DRAWITEMSTRUCT*>(l));
        } else if (d != nullptr && (w == kRestore || w == IDCANCEL)) {
            DrawButton(*d, *reinterpret_cast<const DRAWITEMSTRUCT*>(l));
        }
        return TRUE;
    case WM_PAINT: {
        PAINTSTRUCT paint;
        const HDC dc = BeginPaint(window, &paint);
        if (d != nullptr) {
            PaintFrame(*d, dc);
        }
        EndPaint(window, &paint);
        return 0;
    }
    case WM_CTLCOLORLISTBOX:
        if (d != nullptr) {
            SetBkColor(reinterpret_cast<HDC>(w), kBg);
            return reinterpret_cast<LRESULT>(d->background);
        }
        return DefWindowProcW(window, message, w, l);
    case WM_CTLCOLORSTATIC:
        if (d != nullptr) { // the status on its card, the title in the text colour, the help text dimmer
            const HDC dc = reinterpret_cast<HDC>(w);
            const bool status = reinterpret_cast<HWND>(l) == d->status;
            SetTextColor(dc, status || reinterpret_cast<HWND>(l) == d->title ? kTextColour : kSubText);
            SetBkColor(dc, status ? kCard : kBg);
            return reinterpret_cast<LRESULT>(status ? d->card : d->background);
        }
        return DefWindowProcW(window, message, w, l);
    case WM_COMMAND:
        if (d != nullptr) {
            const int id = LOWORD(w);
            if (id == kRestore) {
                Restore(*d);
            } else if (id == IDCANCEL) {
                Finish(*d);
            } else if (id == IDOK) {
                StartWaiting(*d, Selected(*d) - kSpeedCount, false);
            }
        }
        return 0;
    case WM_TIMER:
        if (d != nullptr && w == kPadTimer) {
            LookAtPad(*d);
        }
        return 0;
    case WM_CLOSE:
        if (d != nullptr) {
            Finish(*d);
        }
        return 0;
    default:
        return DefWindowProcW(window, message, w, l);
    }
}

// The keys and mouse buttons the window looks at before anything else. While a row waits, the
// next fresh key or mouse button is its new binding and nothing else gets it; otherwise Enter or
// a click on a row starts the wait, and Esc or F1 closes the window. True: the message is used up.
bool Intercept(Dialog& d, const MSG& message) {
    if (message.hwnd != d.window && !IsChild(d.window, message.hwnd)) {
        return false;
    }
    if (message.message == WM_KEYDOWN || message.message == WM_SYSKEYDOWN) {
        const size_t key = static_cast<size_t>(message.wParam) & 0xFF;
        const bool fresh = (message.lParam & (1 << 30)) == 0;
        if (fresh) {
            d.key_down_here[key] = true;
        } else if (!d.key_down_here[key]) {
            return true; // a repeat of a key held since before the window opened
        }
        if (d.waiting >= 0) {
            // A key pressed with Alt (Alt+Tab, Alt+F4) is not taken: Alt is refused by itself.
            if (fresh && key == VK_ESCAPE) {
                StopWaiting(d);
                Say(d, L"Nothing changed.");
            } else if (fresh && (key == VK_MENU || GetKeyState(VK_MENU) >= 0)) {
                Caught(d, Binding{Input::kKey, {KeyOf(message.wParam, message.lParam)}});
            }
            return true;
        }
        if ((key == VK_LEFT || key == VK_RIGHT) && GetFocus() == d.list && Selected(d) < kSpeedCount) {
            ChangeSpeed(d, Selected(d), key == VK_RIGHT ? 1 : -1); // held: it repeats
            return true;
        }
        if (fresh && key == VK_RETURN && GetFocus() == d.list) {
            StartWaiting(d, Selected(d) - kSpeedCount, false);
            return true;
        }
        // Enter on a button presses it, as Space does (the buttons are drawn here, and Windows would
        // send Enter to the window as "OK" instead).
        if (fresh && key == VK_RETURN && (GetFocus() == d.restore || GetFocus() == d.close)) {
            if (GetFocus() == d.restore) {
                Restore(d);
            } else {
                Finish(d);
            }
            return true;
        }
        if (fresh && (key == VK_ESCAPE || key == VK_F1)) {
            Finish(d);
            return true;
        }
        return false;
    }
    Binding button;
    if (!MouseOf(message, &button)) {
        return false;
    }
    if (d.waiting >= 0) {
        if (GetTickCount64() >= d.mouse_from) {
            Caught(d, button);
        }
        return true;
    }
    if (message.hwnd == d.list && button.code[0] == Gamepad::kMouseLeft) {
        DispatchMessageW(&message); // the list box chooses the row
        const LRESULT item = SendMessageW(d.list, LB_ITEMFROMPOINT, 0, message.lParam);
        if (HIWORD(item) != 0) {
            return true;
        }
        const int at = LOWORD(item);
        RECT place{};
        SendMessageW(d.list, LB_GETITEMRECT, static_cast<WPARAM>(at), reinterpret_cast<LPARAM>(&place));
        const int x = static_cast<short>(LOWORD(message.lParam)), y = static_cast<short>(HIWORD(message.lParam));
        if (y < RowRect(place, at).top) {
            return true; // the group's title over the row: the row is only chosen
        }
        if (at < kSpeedCount) { // a speed: the bar's left half lowers it, the right raises
            const Bar bar = SpeedBar(RowRect(place, at));
            if (x >= bar.left - 8) {
                ChangeSpeed(d, at, x >= (bar.left + bar.right) / 2 ? 1 : -1);
            }
        } else {
            StartWaiting(d, at - kSpeedCount, true);
        }
        return true;
    }
    return false;
}

const wchar_t* ClassName() {
    static std::once_flag once;
    std::call_once(once, [] {
        WNDCLASSEXW c{sizeof(c)};
        c.lpfnWndProc = &Procedure;
        c.hInstance = GetModuleHandleW(nullptr);
        c.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512)); // the arrow (IDC_ARROW)
        c.hbrBackground = CreateSolidBrush(kBg);                    // kept for the whole run
        c.lpszClassName = L"SecondSonNativeControls";
        RegisterClassExW(&c);
    });
    return L"SecondSonNativeControls";
}

// The first of `faces` this PC has, at `height` pixels (Segoe UI Variable is Windows 11's, Segoe UI
// Windows 10's); Windows' own font when none is there.
HFONT MakeFont(int height, std::initializer_list<const wchar_t*> faces) {
    const HDC screen = GetDC(nullptr);
    HFONT found = nullptr;
    for (const wchar_t* face : faces) {
        const HFONT font = CreateFontW(-height, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                                       OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, face);
        wchar_t got[LF_FACESIZE] = {};
        const HGDIOBJ before = SelectObject(screen, font);
        GetTextFaceW(screen, LF_FACESIZE, got);
        SelectObject(screen, before);
        if (_wcsicmp(got, face) == 0) {
            found = font;
            break;
        }
        DeleteObject(font);
    }
    ReleaseDC(nullptr, screen);
    return found != nullptr ? found : static_cast<HFONT>(GetStockObject(DEFAULT_GUI_FONT));
}

// A dark title bar (Windows 10 20H1 on) in the window's own colours (Windows 11), and dark scroll
// bars for the list, as the launcher's window has. Both are asked of Windows at run time: an older
// one keeps its own look.
void MakeDark(HWND window, HWND list) {
    using SetAttribute = HRESULT(WINAPI*)(HWND, DWORD, LPCVOID, DWORD);
    using SetTheme = HRESULT(WINAPI*)(HWND, LPCWSTR, LPCWSTR);
    if (const HMODULE dwm = LoadLibraryW(L"dwmapi.dll")) {
        if (const auto set = reinterpret_cast<SetAttribute>(GetProcAddress(dwm, "DwmSetWindowAttribute"))) {
            const BOOL dark = TRUE;
            set(window, 20, &dark, sizeof(dark)); // DWMWA_USE_IMMERSIVE_DARK_MODE
            const COLORREF caption = kBg, border = kBorder, text = kTextColour;
            set(window, 35, &caption, sizeof(caption)); // DWMWA_CAPTION_COLOR
            set(window, 34, &border, sizeof(border));   // DWMWA_BORDER_COLOR
            set(window, 36, &text, sizeof(text));       // DWMWA_TEXT_COLOR
        }
    }
    if (const HMODULE theme = LoadLibraryW(L"uxtheme.dll")) {
        if (const auto set = reinterpret_cast<SetTheme>(GetProcAddress(theme, "SetWindowTheme"))) {
            set(list, L"DarkMode_Explorer", nullptr);
        }
    }
}

void Run(bool take_mouse_back) {
    Dialog d;
    d.bindings = Gamepad::CurrentBindings();
    const HINSTANCE instance = GetModuleHandleW(nullptr);
    RECT size{0, 0, kWidth, kHeight};
    const DWORD style = WS_POPUP | WS_CAPTION | WS_SYSMENU;
    const DWORD extended = WS_EX_DLGMODALFRAME | WS_EX_CONTROLPARENT | WS_EX_TOPMOST;
    AdjustWindowRectEx(&size, style, FALSE, extended);
    const int width = size.right - size.left, height = size.bottom - size.top;
    // Over the middle of the game's window (else of the main screen), as ChoiceDialog.
    const HWND owner = static_cast<HWND>(Window::Handle());
    RECT area{0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN)};
    if (owner != nullptr) {
        GetWindowRect(owner, &area);
    }
    const int x = (area.left + area.right - width) / 2, y = (area.top + area.bottom - height) / 2;
    d.window = CreateWindowExW(extended, ClassName(), L"Controls", style, x, y, width, height, owner, nullptr,
                               instance, nullptr);
    if (d.window == nullptr) {
        LOG_WARN(kLog, "the controls window could not be made (error %lu)", GetLastError());
        g_open.store(false);
        return;
    }
    SetWindowLongPtrW(d.window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(&d));
    // The launcher's type: Bahnschrift for titles, Segoe UI (Variable) for the text.
    d.font = MakeFont(16, {L"Segoe UI Variable Text", L"Segoe UI"});
    d.small_font = MakeFont(14, {L"Segoe UI Variable Text", L"Segoe UI"});
    d.strong_font = MakeFont(14, {L"Segoe UI Variable Text Semibold", L"Segoe UI Semibold"});
    d.title_font = MakeFont(32, {L"Bahnschrift Light", L"Segoe UI Light"});
    d.header_font = MakeFont(14, {L"Bahnschrift SemiBold", L"Segoe UI Semibold"});
    d.kicker_font = MakeFont(14, {L"Bahnschrift", L"Segoe UI"});
    d.icon_font = MakeFont(18, {L"Segoe Fluent Icons", L"Segoe MDL2 Assets"});
    d.background = CreateSolidBrush(kBg);
    d.card = CreateSolidBrush(kCard);
    const auto child = [&](const wchar_t* kind, const wchar_t* text, DWORD child_style, int left, int top, int w,
                           int h, int id, HFONT font) {
        const HWND made = CreateWindowExW(0, kind, text, WS_CHILD | WS_VISIBLE | child_style, left, top, w, h,
                                          d.window, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), instance,
                                          nullptr);
        SendMessageW(made, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);
        return made;
    };
    d.title = child(L"STATIC", L"Keys and speeds", SS_LEFT | SS_NOPREFIX, kMargin - 2, kTitleTop,
                    kWidth - 2 * kMargin, kTitleHeight, kTitle, d.title_font);
    child(L"STATIC",
          L"Speeds: left and right change them. Keys: choose a control and press Enter (or click it), then "
          L"press the new key or mouse button. On the controller: cross chooses, circle closes.",
          SS_LEFT | SS_NOPREFIX, kMargin, kTextTop, kWidth - 2 * kMargin, kTextHeight, kText, d.small_font);
    d.list = child(L"LISTBOX", L"",
                   LBS_NOTIFY | LBS_OWNERDRAWVARIABLE | LBS_NOINTEGRALHEIGHT | WS_VSCROLL | WS_TABSTOP,
                   kMargin - kNameLeft, kListTop, kWidth - 2 * (kMargin - kNameLeft), kListHeight, kList, d.font);
    for (int r = 0; r < kItemCount; ++r) {
        SendMessageW(d.list, LB_ADDSTRING, 0, static_cast<LPARAM>(r)); // owner-drawn: the item's number
    }
    SendMessageW(d.list, LB_SETCURSEL, 0, 0);
    d.status = child(L"STATIC", L"Each change works at once and is kept for next time.", SS_LEFT | SS_NOPREFIX,
                     kMargin + 48, kStatusTop + 12, kWidth - 2 * kMargin - 64, kStatusHeight - 22, kStatus,
                     d.small_font);
    d.restore = child(L"BUTTON", L"Restore defaults", BS_OWNERDRAW | WS_TABSTOP, kMargin, kButtonsTop, kButtonWidth,
                      kButtonHeight, kRestore, d.font);
    d.close = child(L"BUTTON", L"Close", BS_OWNERDRAW | WS_TABSTOP, kWidth - kMargin - kButtonWidth, kButtonsTop,
                    kButtonWidth, kButtonHeight, IDCANCEL, d.font);
    for (const HWND button : {d.restore, d.close}) {
        d.button_procedure = reinterpret_cast<WNDPROC>(
            SetWindowLongPtrW(button, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(&ButtonProcedure)));
    }
    MakeDark(d.window, d.list);
    // While the window is open the game sees the controller at rest (it is used here); the
    // keyboard is the window's, and the game's window gave the mouse back when it lost the focus.
    Gamepad::HeldBySystem(true);
    ShowWindow(d.window, SW_SHOW);
    SetForegroundWindow(d.window);
    SetFocus(d.list);
    SetTimer(d.window, kPadTimer, kPadMilliseconds, nullptr);
    g_window.store(d.window);
    LOG_INFO(kLog, "the controls window is open");
    MSG message;
    while (!d.done && GetMessageW(&message, nullptr, 0, 0) > 0) {
        if (Intercept(d, message)) {
            continue;
        }
        if (!IsWindow(d.window) || !IsDialogMessageW(d.window, &message)) {
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
    }
    g_window.store(nullptr);
    for (const HFONT font : {d.font, d.small_font, d.strong_font, d.title_font, d.header_font, d.kicker_font,
                             d.icon_font}) {
        DeleteObject(font); // a stock font (none of the faces was there) is left alone by Windows
    }
    DeleteObject(d.background);
    DeleteObject(d.card);
    Gamepad::HeldBySystem(false);
    if (take_mouse_back) {
        Window::HoldMouseAgain();
    }
    LOG_INFO(kLog, "the controls window closed");
    g_open.store(false);
}

} // namespace

void Open(bool take_mouse_back) {
    std::lock_guard guard(g_open_lock);
    if (g_open.load()) {
        const HWND window = g_window.load();
        if (window != nullptr) {
            SetForegroundWindow(window);
        }
        return;
    }
    g_open.store(true);
    std::thread([take_mouse_back] { Run(take_mouse_back); }).detach();
}

bool IsOpen() {
    return g_open.load();
}

} // namespace Host::ControlsWindow
