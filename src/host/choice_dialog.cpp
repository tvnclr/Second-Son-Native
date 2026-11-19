// SPDX-License-Identifier: GPL-3.0-or-later
#include "host/choice_dialog.h"

#include <windows.h>

#include <mutex>
#include <string>

#include "base/log.h"
#include "base/types.h"
#include "host/gamepad.h"
#include "host/window.h"

namespace Host::ChoiceDialog {
namespace {

constexpr const char* kLog = "host.dialog";
constexpr int kList = 101, kText = 102;
constexpr UINT_PTR kPadTimer = 1;
constexpr UINT kPadMilliseconds = 30;
// The controller's bits, as the PS4 numbers them (libs/pad.cpp, host/gamepad.cpp).
constexpr u32 kUp = 0x10, kDown = 0x40, kCircle = 0x2000, kCross = 0x4000;
constexpr int kWidth = 620, kMargin = 16, kButtonWidth = 140, kButtonHeight = 36, kTextHeight = 64;
constexpr int kListHeight = 300;

struct Dialog {
    const Question* question = nullptr;
    Answer answer;
    bool done = false;
    HWND window = nullptr, list = nullptr;
    // The controller's buttons at the last look; all of them at first, so that a press has to
    // start while the window is open (the press that opened the game's menu does not answer).
    u32 buttons_before = ~0u;
    // The keys pressed while the window is open. A key held since before (the Enter that answered
    // the question before this one, which the game asks a few milliseconds later) repeats, and its
    // repeats would answer this one unseen: only the repeats of keys pressed here count.
    bool key_down_here[256] = {};
};

void Finish(Dialog& d, bool yes) {
    if (d.done) {
        return;
    }
    d.done = true;
    d.answer.yes = yes || d.question->no.empty(); // with one button, any answer is that button
    if (d.list != nullptr) {
        const LRESULT chosen = SendMessageW(d.list, LB_GETCURSEL, 0, 0);
        d.answer.item = chosen == LB_ERR ? d.question->focus : static_cast<size_t>(chosen);
    }
    KillTimer(d.window, kPadTimer);
    DestroyWindow(d.window);
}

// The controller: up and down (or the left stick) move through the list, cross answers with the
// first button, circle with the second.
void LookAtPad(Dialog& d) {
    Gamepad::State pad;
    Gamepad::Read(&pad);
    u32 buttons = pad.buttons;
    buttons |= pad.left_y < 0x40 ? kUp : 0;
    buttons |= pad.left_y > 0xC0 ? kDown : 0;
    const u32 pressed = buttons & ~d.buttons_before;
    d.buttons_before = buttons;
    if ((pressed & kCross) != 0) {
        Finish(d, true);
    } else if ((pressed & kCircle) != 0) {
        Finish(d, false);
    } else if (d.list != nullptr && (pressed & (kUp | kDown)) != 0) {
        const LRESULT count = SendMessageW(d.list, LB_GETCOUNT, 0, 0);
        LRESULT at = SendMessageW(d.list, LB_GETCURSEL, 0, 0);
        at = at == LB_ERR ? 0 : at + ((pressed & kDown) != 0 ? 1 : -1);
        at = at < 0 ? 0 : at >= count ? count - 1 : at;
        SendMessageW(d.list, LB_SETCURSEL, static_cast<WPARAM>(at), 0);
    }
}

LRESULT CALLBACK Procedure(HWND window, UINT message, WPARAM w, LPARAM l) {
    Dialog* d = reinterpret_cast<Dialog*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    switch (message) {
    case WM_COMMAND:
        if (d != nullptr) {
            const int id = LOWORD(w);
            if (id == IDOK || (id == kList && HIWORD(w) == LBN_DBLCLK)) {
                Finish(*d, true);
            } else if (id == IDCANCEL) {
                Finish(*d, false);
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
            Finish(*d, false);
        }
        return 0;
    default:
        return DefWindowProcW(window, message, w, l);
    }
}

const wchar_t* ClassName() {
    static std::once_flag once;
    std::call_once(once, [] {
        WNDCLASSEXW c{sizeof(c)};
        c.lpfnWndProc = &Procedure;
        c.hInstance = GetModuleHandleW(nullptr);
        c.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512)); // the arrow (IDC_ARROW)
        c.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_BTNFACE + 1);
        c.lpszClassName = L"SecondSonNativeQuestion";
        RegisterClassExW(&c);
    });
    return L"SecondSonNativeQuestion";
}

// A text for the log, in UTF-8 (the log writes bytes as they come).
std::string Narrow(const std::wstring& text) {
    std::string out;
    if (text.empty()) {
        return out;
    }
    const int length =
        WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
    out.resize(static_cast<size_t>(length > 0 ? length : 0));
    if (length > 0) {
        WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), length, nullptr,
                            nullptr);
    }
    return out;
}

} // namespace

Answer Ask(const Question& question) {
    Dialog d;
    d.question = &question;
    d.answer.item = question.focus;
    const HINSTANCE instance = GetModuleHandleW(nullptr);
    const bool has_list = !question.items.empty();
    const int client_height = kMargin + kTextHeight + (has_list ? kListHeight + kMargin : 0) + kButtonHeight + kMargin;
    RECT size{0, 0, kWidth, client_height};
    const DWORD style = WS_POPUP | WS_CAPTION | WS_SYSMENU;
    const DWORD extended = WS_EX_DLGMODALFRAME | WS_EX_CONTROLPARENT | WS_EX_TOPMOST;
    AdjustWindowRectEx(&size, style, FALSE, extended);
    const int width = size.right - size.left, height = size.bottom - size.top;
    // Over the middle of the game's window (else of the main screen).
    const HWND owner = static_cast<HWND>(Window::Handle());
    RECT area{0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN)};
    if (owner != nullptr) {
        GetWindowRect(owner, &area);
    }
    const int x = (area.left + area.right - width) / 2, y = (area.top + area.bottom - height) / 2;
    d.window = CreateWindowExW(extended, ClassName(), question.title.c_str(), style, x, y, width, height, owner,
                               nullptr, instance, nullptr);
    if (d.window == nullptr) {
        LOG_WARN(kLog, "the question window could not be made (error %lu): answered with the first button",
                 GetLastError());
        d.answer.yes = true;
        return d.answer;
    }
    SetWindowLongPtrW(d.window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(&d));
    const HFONT font = CreateFontW(-18, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                                   CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
    const auto child = [&](const wchar_t* kind, const wchar_t* text, DWORD child_style, int left, int top, int w,
                           int h, int id, DWORD child_extended = 0) {
        const HWND made = CreateWindowExW(child_extended, kind, text, WS_CHILD | WS_VISIBLE | child_style, left, top, w,
                                          h, d.window, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), instance,
                                          nullptr);
        SendMessageW(made, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);
        return made;
    };
    child(L"STATIC", question.text.c_str(), SS_LEFT, kMargin, kMargin, kWidth - 2 * kMargin, kTextHeight, kText);
    int top = kMargin + kTextHeight;
    if (has_list) {
        d.list = child(L"LISTBOX", L"", LBS_NOTIFY | WS_VSCROLL | WS_TABSTOP | LBS_NOINTEGRALHEIGHT, kMargin, top,
                       kWidth - 2 * kMargin, kListHeight, kList, WS_EX_CLIENTEDGE);
        for (const std::wstring& item : question.items) {
            SendMessageW(d.list, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(item.c_str()));
        }
        SendMessageW(d.list, LB_SETCURSEL, question.focus < question.items.size() ? question.focus : 0, 0);
        top += kListHeight + kMargin;
    }
    int right = kWidth - kMargin;
    if (!question.no.empty()) {
        child(L"BUTTON", question.no.c_str(), BS_PUSHBUTTON | WS_TABSTOP, right - kButtonWidth, top, kButtonWidth,
              kButtonHeight, IDCANCEL);
        right -= kButtonWidth + kMargin;
    }
    const HWND first = child(L"BUTTON", question.yes.c_str(), BS_DEFPUSHBUTTON | WS_TABSTOP, right - kButtonWidth,
                             top, kButtonWidth, kButtonHeight, IDOK);
    // The keyboard goes to the window only when the game's window had it: a test run of the port
    // (no hands, another program in front) does not take it from what the owner is using.
    const bool take_keyboard = Window::Focused();
    ShowWindow(d.window, take_keyboard ? SW_SHOW : SW_SHOWNOACTIVATE);
    RedrawWindow(d.window, nullptr, nullptr, RDW_INVALIDATE | RDW_ALLCHILDREN | RDW_UPDATENOW);
    if (take_keyboard) {
        SetForegroundWindow(d.window);
        SetFocus(d.list != nullptr ? d.list : first);
    }
    SetTimer(d.window, kPadTimer, kPadMilliseconds, nullptr);
    LOG_INFO(kLog, "asking the player: \"%s\" (%zu item(s))", Narrow(question.text).c_str(), question.items.size());
    MSG message;
    while (!d.done && GetMessageW(&message, nullptr, 0, 0) > 0) {
        if (message.message == WM_KEYDOWN || message.message == WM_SYSKEYDOWN) {
            const size_t key = static_cast<size_t>(message.wParam) & 0xFF;
            if ((message.lParam & (1 << 30)) == 0) { // a fresh press
                d.key_down_here[key] = true;
            } else if (!d.key_down_here[key]) {
                continue; // a repeat of a key held since before the window opened
            }
        }
        if (!IsWindow(d.window) || !IsDialogMessageW(d.window, &message)) {
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
    }
    DeleteObject(font);
    const std::string chosen = Narrow(d.answer.yes ? question.yes : question.no);
    if (has_list) {
        LOG_INFO(kLog, "the player answered: %s, item %zu", chosen.c_str(), d.answer.item);
    } else {
        LOG_INFO(kLog, "the player answered: %s", chosen.c_str());
    }
    return d.answer;
}

} // namespace Host::ChoiceDialog
