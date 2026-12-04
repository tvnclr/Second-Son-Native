// SPDX-License-Identifier: GPL-3.0-or-later
#include "host/choice_dialog.h"

#include <windows.h>

#include <algorithm>
#include <initializer_list>
#include <mutex>
#include <string>

#include "base/log.h"
#include "base/types.h"
#include "host/gamepad.h"
#include "host/window.h"

namespace Host::ChoiceDialog {
namespace {

constexpr const char* kLog = "host.dialog";
constexpr int kList = 101;
constexpr UINT_PTR kPadTimer = 1;
constexpr UINT kPadMilliseconds = 30;
// The controller's bits, as the PS4 numbers them (libs/pad.cpp, host/gamepad.cpp).
constexpr u32 kUp = 0x10, kDown = 0x40, kCircle = 0x2000, kCross = 0x4000;
constexpr int kWidth = 640, kMargin = 24, kButtonWidth = 150, kButtonHeight = 40, kGap = 12;
constexpr int kKickerHeight = 20, kRowHeight = 44, kMostRows = 7, kTextLine = 24;

// The launcher's colours (launcher\SecondSonLauncher\Themes\Theme.xaml), as the controls window
// (F1) uses them: the port's own windows share one look.
constexpr COLORREF kBg = RGB(0x0E, 0x0F, 0x12);
constexpr COLORREF kCard = RGB(0x19, 0x1C, 0x22);
constexpr COLORREF kCardHover = RGB(0x21, 0x25, 0x2C);
constexpr COLORREF kInput = RGB(0x1B, 0x1E, 0x24);
constexpr COLORREF kBorder = RGB(0x2B, 0x30, 0x38);
constexpr COLORREF kDivider = RGB(0x22, 0x26, 0x2D);
constexpr COLORREF kTextColour = RGB(0xEC, 0xED, 0xEF);
constexpr COLORREF kSubText = RGB(0x95, 0x9B, 0xA4);
constexpr COLORREF kAccent = RGB(0xE0, 0x45, 0x2B);
constexpr COLORREF kAccentPressed = RGB(0xC2, 0x38, 0x20);
constexpr COLORREF kWhite = RGB(0xFF, 0xFF, 0xFF);

struct Dialog {
    const Question* question = nullptr;
    Answer answer;
    bool done = false;
    HWND window = nullptr, list = nullptr;
    HFONT font = nullptr, strong_font = nullptr, kicker_font = nullptr;
    HBRUSH background = nullptr;
    std::wstring kicker; // the title, as the small line over the question
    RECT text_place{};   // where the question is written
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

// ---- The look: flat fills and rounded boxes with GDI's stock DC brush and pen ----

void Fill(HDC dc, const RECT& area, COLORREF colour) {
    SetDCBrushColor(dc, colour);
    FillRect(dc, &area, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
}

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

// The first of `faces` this PC has, at `height` pixels; Windows' own font when none is there.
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

// A dark title bar in the window's own colours and dark scroll bars for the list, asked of
// Windows at run time (an older Windows keeps its own look), as the controls window does.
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
    if (list != nullptr) {
        if (const HMODULE theme = LoadLibraryW(L"uxtheme.dll")) {
            if (const auto set = reinterpret_cast<SetTheme>(GetProcAddress(theme, "SetWindowTheme"))) {
                set(list, L"DarkMode_Explorer", nullptr);
            }
        }
    }
}

// One line of the list: a card with an accent edge for the chosen one, a thin line under the others.
void DrawItem(const Dialog& d, const DRAWITEMSTRUCT& item) {
    const HDC dc = item.hDC;
    Fill(dc, item.rcItem, kBg);
    if (item.itemID == static_cast<UINT>(-1)) {
        return;
    }
    const bool selected = (item.itemState & ODS_SELECTED) != 0;
    RECT row = item.rcItem;
    if (selected) {
        RoundBox(dc, RECT{row.left + 1, row.top + 2, row.right - 1, row.bottom - 2}, 8, kCard, kAccent);
    } else {
        Fill(dc, RECT{row.left + 12, row.bottom - 1, row.right - 12, row.bottom}, kDivider);
    }
    const LRESULT length = SendMessageW(item.hwndItem, LB_GETTEXTLEN, item.itemID, 0);
    std::wstring text(length > 0 ? static_cast<size_t>(length) : 0, L'\0');
    if (length > 0) {
        SendMessageW(item.hwndItem, LB_GETTEXT, item.itemID, reinterpret_cast<LPARAM>(text.data()));
    }
    Write(dc, selected ? d.strong_font : d.font, selected ? kTextColour : kSubText, text,
          RECT{row.left + 16, row.top, row.right - 16, row.bottom},
          DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
}

// A button: the first one (the answer of cross and Enter) in the accent colour.
void DrawButton(const Dialog& d, const DRAWITEMSTRUCT& item) {
    const bool first = item.CtlID == IDOK;
    const bool pressed = (item.itemState & ODS_SELECTED) != 0;
    const bool focused = (item.itemState & ODS_FOCUS) != 0;
    const HDC dc = item.hDC;
    Fill(dc, item.rcItem, kBg);
    COLORREF fill = pressed ? kCardHover : kInput;
    COLORREF edge = focused ? kAccent : kBorder;
    if (first) {
        fill = pressed ? kAccentPressed : kAccent;
        edge = focused ? kTextColour : fill;
    }
    RoundBox(dc, item.rcItem, 6, fill, edge);
    wchar_t text[96] = {};
    GetWindowTextW(item.hwndItem, text, static_cast<int>(std::size(text)));
    Write(dc, d.strong_font, first ? kWhite : kTextColour, text, item.rcItem, DT_SINGLELINE | DT_VCENTER | DT_CENTER);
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
    case WM_MEASUREITEM: {
        MEASUREITEMSTRUCT* measure = reinterpret_cast<MEASUREITEMSTRUCT*>(l);
        if (measure != nullptr && measure->CtlID == kList) {
            measure->itemHeight = kRowHeight;
            return TRUE;
        }
        break;
    }
    case WM_DRAWITEM: {
        const DRAWITEMSTRUCT* item = reinterpret_cast<const DRAWITEMSTRUCT*>(l);
        if (d != nullptr && item != nullptr) {
            if (item->CtlType == ODT_LISTBOX) {
                DrawItem(*d, *item);
            } else {
                DrawButton(*d, *item);
            }
            return TRUE;
        }
        break;
    }
    case WM_CTLCOLORLISTBOX:
        if (d != nullptr) {
            SetBkColor(reinterpret_cast<HDC>(w), kBg);
            return reinterpret_cast<LRESULT>(d->background);
        }
        break;
    case WM_ERASEBKGND:
        if (d != nullptr) {
            RECT client;
            GetClientRect(window, &client);
            Fill(reinterpret_cast<HDC>(w), client, kBg);
            return 1;
        }
        break;
    case WM_PAINT:
        if (d != nullptr) {
            PAINTSTRUCT paint;
            const HDC dc = BeginPaint(window, &paint);
            Write(dc, d->kicker_font, kSubText, d->kicker,
                  RECT{kMargin, kMargin, kWidth - kMargin, kMargin + kKickerHeight}, DT_SINGLELINE | DT_VCENTER);
            Write(dc, d->font, kTextColour, d->question->text, d->text_place, DT_WORDBREAK);
            EndPaint(window, &paint);
            return 0;
        }
        break;
    case WM_CLOSE:
        if (d != nullptr) {
            Finish(*d, false);
        }
        return 0;
    default:
        break;
    }
    return DefWindowProcW(window, message, w, l);
}

const wchar_t* ClassName() {
    static std::once_flag once;
    std::call_once(once, [] {
        WNDCLASSEXW c{sizeof(c)};
        c.lpfnWndProc = &Procedure;
        c.hInstance = GetModuleHandleW(nullptr);
        c.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512)); // the arrow (IDC_ARROW)
        c.hIcon = LoadIconW(c.hInstance, MAKEINTRESOURCEW(1));     // the port's icon (ssn.rc)
        c.hbrBackground = CreateSolidBrush(kBg);                   // kept for the whole run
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

// "Second Son - Save" as the small line over the question: "SECOND SON  /  SAVE".
std::wstring KickerOf(const std::wstring& title) {
    std::wstring kicker = title;
    const size_t dash = kicker.find(L" - ");
    if (dash != std::wstring::npos) {
        kicker.replace(dash, 3, L"  /  ");
    }
    CharUpperBuffW(kicker.data(), static_cast<DWORD>(kicker.size()));
    return kicker;
}

} // namespace

Answer Ask(const Question& question) {
    Dialog d;
    d.question = &question;
    d.answer.item = question.focus;
    d.kicker = KickerOf(question.title);
    const HINSTANCE instance = GetModuleHandleW(nullptr);
    // The launcher's type: Bahnschrift for the small title, Segoe UI (Variable) for the text.
    d.font = MakeFont(17, {L"Segoe UI Variable Text", L"Segoe UI"});
    d.strong_font = MakeFont(17, {L"Segoe UI Variable Text Semibold", L"Segoe UI Semibold"});
    d.kicker_font = MakeFont(14, {L"Bahnschrift SemiBold", L"Segoe UI Semibold"});
    d.background = CreateSolidBrush(kBg);
    // The question takes the lines it needs (a message of the game's can be long).
    RECT measured{0, 0, kWidth - 2 * kMargin, 0};
    {
        const HDC screen = GetDC(nullptr);
        const HGDIOBJ before = SelectObject(screen, d.font);
        DrawTextW(screen, question.text.c_str(), -1, &measured, DT_WORDBREAK | DT_CALCRECT | DT_NOPREFIX);
        SelectObject(screen, before);
        ReleaseDC(nullptr, screen);
    }
    const int text_height = std::clamp(static_cast<int>(measured.bottom), kTextLine, 12 * kTextLine);
    const bool has_list = !question.items.empty();
    const int rows = static_cast<int>(std::min<size_t>(question.items.size(), kMostRows));
    const int list_height = rows * kRowHeight;
    int top = kMargin + kKickerHeight + kGap;
    d.text_place = RECT{kMargin, top, kWidth - kMargin, top + text_height};
    top += text_height + kMargin;
    const int list_top = top;
    top += has_list ? list_height + kMargin : 0;
    const int client_height = top + kButtonHeight + kMargin;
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
    const auto release = [&d] {
        for (const HFONT font : {d.font, d.strong_font, d.kicker_font}) {
            if (font != nullptr && font != GetStockObject(DEFAULT_GUI_FONT)) {
                DeleteObject(font);
            }
        }
        DeleteObject(d.background);
    };
    d.window = CreateWindowExW(extended, ClassName(), question.title.c_str(), style, x, y, width, height, owner,
                               nullptr, instance, nullptr);
    if (d.window == nullptr) {
        LOG_WARN(kLog, "the question window could not be made (error %lu): answered with the first button",
                 GetLastError());
        release();
        d.answer.yes = true;
        return d.answer;
    }
    SetWindowLongPtrW(d.window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(&d));
    const auto child = [&](const wchar_t* kind, const wchar_t* text, DWORD child_style, int left, int child_top, int w,
                           int h, int id) {
        const HWND made = CreateWindowExW(0, kind, text, WS_CHILD | WS_VISIBLE | child_style, left, child_top, w, h,
                                          d.window, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), instance,
                                          nullptr);
        SendMessageW(made, WM_SETFONT, reinterpret_cast<WPARAM>(d.font), TRUE);
        return made;
    };
    if (has_list) {
        d.list = child(L"LISTBOX", L"",
                       LBS_NOTIFY | LBS_OWNERDRAWFIXED | LBS_HASSTRINGS | LBS_NOINTEGRALHEIGHT | WS_VSCROLL | WS_TABSTOP,
                       kMargin, list_top, kWidth - 2 * kMargin, list_height, kList);
        for (const std::wstring& item : question.items) {
            SendMessageW(d.list, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(item.c_str()));
        }
        SendMessageW(d.list, LB_SETCURSEL, question.focus < question.items.size() ? question.focus : 0, 0);
    }
    MakeDark(d.window, d.list);
    int right = kWidth - kMargin;
    if (!question.no.empty()) {
        child(L"BUTTON", question.no.c_str(), BS_OWNERDRAW | WS_TABSTOP, right - kButtonWidth, top, kButtonWidth,
              kButtonHeight, IDCANCEL);
        right -= kButtonWidth + kGap;
    }
    const HWND first = child(L"BUTTON", question.yes.c_str(), BS_OWNERDRAW | WS_TABSTOP, right - kButtonWidth, top,
                             kButtonWidth, kButtonHeight, IDOK);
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
    release();
    const std::string chosen = Narrow(d.answer.yes ? question.yes : question.no);
    if (has_list) {
        LOG_INFO(kLog, "the player answered: %s, item %zu", chosen.c_str(), d.answer.item);
    } else {
        LOG_INFO(kLog, "the player answered: %s", chosen.c_str());
    }
    return d.answer;
}

} // namespace Host::ChoiceDialog
