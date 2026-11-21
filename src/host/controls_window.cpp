// SPDX-License-Identifier: GPL-3.0-or-later
#include "host/controls_window.h"

#include <windows.h>

#include <atomic>
#include <cwchar>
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
constexpr int kList = 101, kText = 102, kStatus = 103, kRestore = 104;
constexpr UINT_PTR kPadTimer = 1;
constexpr UINT kPadMilliseconds = 30;
// The controller's bits, as the PS4 numbers them (libs/pad.cpp, host/gamepad.cpp).
constexpr u32 kUp = 0x10, kDown = 0x40, kCircle = 0x2000, kCross = 0x4000;
constexpr int kWidth = 700, kMargin = 16, kButtonWidth = 180, kButtonHeight = 36, kTextHeight = 52;
constexpr int kRowHeight = 28, kListHeight = 17 * kRowHeight, kNameWidth = 360, kStatusHeight = 48;

// A row of the list: the first key or mouse button bound to `control`, or (`way` 0..3: up, left,
// down, right) one key of its four-key binding (the d-pad, the sticks).
struct Row {
    const wchar_t* name;
    Control control;
    int way = -1;
};

constexpr Row kRows[] = {
    {L"X (pular)", Control::kCross},
    {L"Bolinha (esquivar/soltar)", Control::kCircle},
    {L"Quadrado (corpo a corpo)", Control::kSquare},
    {L"Triângulo (interagir)", Control::kTriangle},
    {L"L1", Control::kL1},
    {L"R1", Control::kR1},
    {L"L2 (mirar)", Control::kL2},
    {L"R2 (atirar)", Control::kR2},
    {L"L3", Control::kL3},
    {L"R3", Control::kR3},
    {L"Options", Control::kOptions},
    {L"Touch pad (meio)", Control::kTouchPad},
    {L"Touch pad (metade esquerda)", Control::kTouchPadLeft},
    {L"Touch pad (metade direita)", Control::kTouchPadRight},
    {L"Direcional para cima", Control::kDpad, 0},
    {L"Direcional para baixo", Control::kDpad, 2},
    {L"Direcional para a esquerda", Control::kDpad, 1},
    {L"Direcional para a direita", Control::kDpad, 3},
    {L"Andar para a frente (analógico esquerdo)", Control::kLeftStick, 0},
    {L"Andar para trás (analógico esquerdo)", Control::kLeftStick, 2},
    {L"Andar para a esquerda (analógico esquerdo)", Control::kLeftStick, 1},
    {L"Andar para a direita (analógico esquerdo)", Control::kLeftStick, 3},
    {L"Olhar para cima (analógico direito)", Control::kRightStick, 0},
    {L"Olhar para baixo (analógico direito)", Control::kRightStick, 2},
    {L"Olhar para a esquerda (analógico direito)", Control::kRightStick, 1},
    {L"Olhar para a direita (analógico direito)", Control::kRightStick, 3},
};
constexpr int kRowCount = static_cast<int>(std::size(kRows));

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
    case Control::kDpad: return L"o direcional";
    case Control::kLeftStick: return L"o analógico esquerdo";
    case Control::kRightStick: return L"o analógico direito";
    default: break;
    }
    for (const Row& row : kRows) {
        if (row.control == control && row.way < 0) {
            return row.name;
        }
    }
    return L"outro controle";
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
    } kNames[] = {{VK_SPACE, L"Espaço"},
                  {VK_RETURN, L"Enter"},
                  {VK_ESCAPE, L"Esc"},
                  {VK_TAB, L"Tab"},
                  {VK_BACK, L"Backspace"},
                  {VK_CAPITAL, L"Caps Lock"},
                  {VK_SHIFT, L"Shift"},
                  {VK_LSHIFT, L"Shift esq."},
                  {VK_RSHIFT, L"Shift dir."},
                  {VK_CONTROL, L"Ctrl"},
                  {VK_LCONTROL, L"Ctrl esq."},
                  {VK_RCONTROL, L"Ctrl dir."},
                  {VK_MENU, L"Alt"},
                  {VK_LMENU, L"Alt esq."},
                  {VK_RMENU, L"Alt dir."},
                  {VK_LWIN, L"Windows"},
                  {VK_RWIN, L"Windows"},
                  {VK_APPS, L"Menu"},
                  {VK_INSERT, L"Insert"},
                  {VK_DELETE, L"Delete"},
                  {VK_HOME, L"Home"},
                  {VK_END, L"End"},
                  {VK_PRIOR, L"Page Up"},
                  {VK_NEXT, L"Page Down"},
                  {VK_UP, L"Seta para cima"},
                  {VK_DOWN, L"Seta para baixo"},
                  {VK_LEFT, L"Seta para a esquerda"},
                  {VK_RIGHT, L"Seta para a direita"},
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
    swprintf(text, std::size(text), L"Tecla %02X", key);
    return text;
}

std::wstring InputName(const Binding& binding) {
    if (binding.input == Input::kKey) {
        return KeyName(binding.code[0]);
    }
    static constexpr const wchar_t* kMouseNames[] = {
        L"Botão esq. do mouse", L"Botão dir. do mouse",      L"Botão do meio do mouse",  L"Botão 4 do mouse",
        L"Botão 5 do mouse",    L"Rodinha para a frente",     L"Rodinha para trás"};
    if (binding.input == Input::kMouseButton && binding.code[0] < std::size(kMouseNames)) {
        return kMouseNames[binding.code[0]];
    }
    return L"(nenhuma)";
}

// The text of a row's second column: its key or mouse button, and the extra ones the control has.
std::wstring RowText(const Bindings& bindings, const Row& row) {
    const List& list = ListOf(bindings, row.control);
    const Binding main = RowInput(bindings, row);
    std::wstring text = InputName(main);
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
            extras = binding.input == Input::kMouseMove ? L"o mouse" : extras;
        }
    }
    return extras.empty() ? text : text + L" (também " + extras + L")";
}

// Why the port keeps a key for itself, or null when it may be bound.
const wchar_t* Reserved(u8 key) {
    switch (key) {
    case VK_OEM_MINUS:
    case VK_OEM_PLUS: return L"muda a velocidade do mouse";
    case 'Z':
    case 'X': return L"é o sensor de movimento (lata de spray)";
    case 'T': return L"é o dedo parado no touch pad";
    case VK_F9: return L"é a busca de figuras";
    case VK_F1: return L"abre esta janela";
    case VK_MENU:
    case VK_LMENU:
    case VK_RMENU:
    case VK_LWIN:
    case VK_RWIN: return L"fica com o Windows";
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
    HWND window = nullptr, list = nullptr, status = nullptr, restore = nullptr, close = nullptr;
    HFONT font = nullptr;
    int waiting = -1;          // the row waiting for its new key, -1 none
    ULONGLONG mouse_from = 0;  // a wait started by a click: mouse buttons count from then (not the double click)
    int place = 0;             // where the controller is: 0 the list, 1 Restaurar padrão, 2 Fechar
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

void StartWaiting(Dialog& d, int row, bool by_mouse) {
    if (row < 0 || row >= kRowCount) {
        return;
    }
    d.waiting = row;
    d.mouse_from = GetTickCount64() + (by_mouse ? GetDoubleClickTime() : 0);
    SendMessageW(d.list, LB_SETCURSEL, static_cast<WPARAM>(row), 0);
    Say(d, std::wstring(L"Aperte a nova tecla ou o botão do mouse para ") + kRows[row].name +
               L". Esc (ou bolinha) cancela.");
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
        Say(d, std::wstring(row.name) + L" já é " + name + L".");
        return;
    }
    std::wstring said = std::wstring(row.name) + L" agora é " + name + L".";
    bool swapped = false;
    Use use;
    for (int guard = 0; guard < 64 && FindUse(d.bindings, input, &use); ++guard) {
        const int other = RowOfUse(d.bindings, use);
        if (other >= 0 && other != self && !swapped) {
            swapped = true;
            SetRowInput(d.bindings, kRows[other], old);
            const Binding now = RowInput(d.bindings, kRows[other]);
            said += L" " + name + L" era de " + kRows[other].name +
                    (now.input == Input::kNone ? std::wstring(L", que ficou sem tecla.")
                                               : L", que ficou com " + InputName(now) + L".");
        } else {
            RemoveUse(d.bindings, use);
            if (use.control != row.control) {
                said += L" " + name + L" deixou de ser " + ControlName(use.control) + L".";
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
            Say(d, KeyName(input.code[0]) + L" não pode ser usada: " + why + L". Aperte outra; Esc cancela.");
            return;
        }
    } else if (kRows[row].way >= 0) {
        Say(d, L"O direcional e os analógicos só aceitam teclas. Aperte uma tecla; Esc cancela.");
        return;
    }
    StopWaiting(d);
    Bind(d, row, input);
}

void Restore(Dialog& d) {
    StopWaiting(d);
    d.bindings = Gamepad::DefaultBindings();
    Apply(d);
    Say(d, L"As teclas padrão voltaram.");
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
    const u32 pressed = buttons & ~d.buttons_before;
    d.buttons_before = buttons;
    const HWND focus = GetFocus(); // in step with the keyboard and the mouse (Tab, a click)
    d.place = focus == d.list ? 0 : focus == d.restore ? 1 : focus == d.close ? 2 : d.place;
    if (d.waiting >= 0) {
        if ((pressed & kCircle) != 0) {
            StopWaiting(d);
            Say(d, L"Nada mudou.");
        }
        return;
    }
    if ((pressed & kCircle) != 0) {
        Finish(d);
    } else if ((pressed & kCross) != 0) {
        if (d.place == 0) {
            StartWaiting(d, Selected(d), false);
        } else if (d.place == 1) {
            Restore(d);
        } else {
            Finish(d);
        }
    } else if ((pressed & (kUp | kDown)) != 0) {
        const bool down = (pressed & kDown) != 0;
        if (d.place == 0) {
            const int at = Selected(d);
            if (down && at >= kRowCount - 1) {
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

void DrawRow(const Dialog& d, const DRAWITEMSTRUCT& item) {
    if (item.itemID >= static_cast<UINT>(kRowCount)) {
        return;
    }
    const Row& row = kRows[item.itemID];
    const bool selected = (item.itemState & ODS_SELECTED) != 0;
    const HDC dc = item.hDC;
    FillRect(dc, &item.rcItem, GetSysColorBrush(selected ? COLOR_HIGHLIGHT : COLOR_WINDOW));
    const HGDIOBJ font_before = SelectObject(dc, d.font);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, GetSysColor(selected ? COLOR_HIGHLIGHTTEXT : COLOR_WINDOWTEXT));
    constexpr UINT kFormat = DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_END_ELLIPSIS;
    RECT name = item.rcItem;
    name.left += 8;
    name.right = name.left + kNameWidth < item.rcItem.right ? name.left + kNameWidth : item.rcItem.right;
    DrawTextW(dc, row.name, -1, &name, kFormat);
    const std::wstring keys =
        d.waiting == static_cast<int>(item.itemID) ? std::wstring(L"aperte a nova tecla…") : RowText(d.bindings, row);
    RECT place = item.rcItem;
    place.left = name.right + 8;
    place.right -= 8;
    DrawTextW(dc, keys.c_str(), -1, &place, kFormat);
    SelectObject(dc, font_before);
    if ((item.itemState & ODS_FOCUS) != 0) {
        DrawFocusRect(dc, &item.rcItem);
    }
}

LRESULT CALLBACK Procedure(HWND window, UINT message, WPARAM w, LPARAM l) {
    Dialog* d = reinterpret_cast<Dialog*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    switch (message) {
    case WM_MEASUREITEM:
        reinterpret_cast<MEASUREITEMSTRUCT*>(l)->itemHeight = kRowHeight;
        return TRUE;
    case WM_DRAWITEM:
        if (d != nullptr && w == kList) {
            DrawRow(*d, *reinterpret_cast<const DRAWITEMSTRUCT*>(l));
        }
        return TRUE;
    case WM_COMMAND:
        if (d != nullptr) {
            const int id = LOWORD(w);
            if (id == kRestore) {
                Restore(*d);
            } else if (id == IDCANCEL) {
                Finish(*d);
            } else if (id == IDOK) {
                StartWaiting(*d, Selected(*d), false);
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
                Say(d, L"Nada mudou.");
            } else if (fresh && (key == VK_MENU || GetKeyState(VK_MENU) >= 0)) {
                Caught(d, Binding{Input::kKey, {KeyOf(message.wParam, message.lParam)}});
            }
            return true;
        }
        if (fresh && key == VK_RETURN && GetFocus() == d.list) {
            StartWaiting(d, Selected(d), false);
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
        if (HIWORD(item) == 0) {
            StartWaiting(d, LOWORD(item), true);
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
        c.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_BTNFACE + 1);
        c.lpszClassName = L"SecondSonNativeControls";
        RegisterClassExW(&c);
    });
    return L"SecondSonNativeControls";
}

void Run(bool take_mouse_back) {
    Dialog d;
    d.bindings = Gamepad::CurrentBindings();
    const HINSTANCE instance = GetModuleHandleW(nullptr);
    const int buttons_top = kMargin + kTextHeight + kListHeight + 8 + kStatusHeight + kMargin;
    RECT size{0, 0, kWidth, buttons_top + kButtonHeight + kMargin};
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
    d.window = CreateWindowExW(extended, ClassName(), L"Controles", style, x, y, width, height, owner, nullptr,
                               instance, nullptr);
    if (d.window == nullptr) {
        LOG_WARN(kLog, "the controls window could not be made (error %lu)", GetLastError());
        g_open.store(false);
        return;
    }
    SetWindowLongPtrW(d.window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(&d));
    d.font = CreateFontW(-18, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                         CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
    const auto child = [&](const wchar_t* kind, const wchar_t* text, DWORD child_style, int left, int top, int w,
                           int h, int id, DWORD child_extended = 0) {
        const HWND made = CreateWindowExW(child_extended, kind, text, WS_CHILD | WS_VISIBLE | child_style, left, top, w,
                                          h, d.window, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), instance,
                                          nullptr);
        SendMessageW(made, WM_SETFONT, reinterpret_cast<WPARAM>(d.font), TRUE);
        return made;
    };
    child(L"STATIC",
          L"Escolha um controle e aperte Enter (ou clique nele); depois aperte a nova tecla ou o botão do mouse. "
          L"No controle: X escolhe, bolinha fecha.",
          SS_LEFT, kMargin, kMargin, kWidth - 2 * kMargin, kTextHeight, kText);
    int top = kMargin + kTextHeight;
    d.list = child(L"LISTBOX", L"",
                   LBS_NOTIFY | LBS_OWNERDRAWFIXED | LBS_NOINTEGRALHEIGHT | WS_VSCROLL | WS_TABSTOP, kMargin, top,
                   kWidth - 2 * kMargin, kListHeight, kList, WS_EX_CLIENTEDGE);
    for (int r = 0; r < kRowCount; ++r) {
        SendMessageW(d.list, LB_ADDSTRING, 0, static_cast<LPARAM>(r)); // owner-drawn: the row's number
    }
    SendMessageW(d.list, LB_SETCURSEL, 0, 0);
    top += kListHeight + 8;
    d.status = child(L"STATIC", L"Cada troca vale na hora e fica guardada para a próxima vez.", SS_LEFT, kMargin, top,
                     kWidth - 2 * kMargin, kStatusHeight, kStatus);
    d.restore = child(L"BUTTON", L"Restaurar padrão", BS_PUSHBUTTON | WS_TABSTOP, kMargin, buttons_top, kButtonWidth,
                      kButtonHeight, kRestore);
    d.close = child(L"BUTTON", L"Fechar", BS_PUSHBUTTON | WS_TABSTOP, kWidth - kMargin - kButtonWidth, buttons_top,
                    kButtonWidth, kButtonHeight, IDCANCEL);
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
    DeleteObject(d.font);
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
