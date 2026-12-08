// SPDX-License-Identifier: GPL-3.0-or-later
#include "base/log.h"
#include "core/runtime.h"
#include "host/notice.h"

#include <mutex>
#include <string>

#include <windows.h>

#include "host/window.h"

namespace Host::Notice {
namespace {

constexpr const wchar_t* kClassName = L"SecondSonNativeNotice";
constexpr UINT kMessageShow = WM_APP + 1;
constexpr UINT kMessageHide = WM_APP + 2;
constexpr UINT_PTR kHideTimer = 1, kFocusTimer = 2;
bool g_wanted = false, g_hint = false; // the window's thread only: something is to be shown; it is a hint
bool g_shown_small = false;             // the window's thread only: what is shown is a small notice
HFONT g_small_font = nullptr;           // the window's thread only

std::mutex g_lock;
std::wstring g_text; // waiting to be shown when the window is made (g_pending)
bool g_pending = false;
unsigned g_milliseconds = 2500; // 0: a hint (no time limit, near the bottom)
bool g_small = false;           // waiting: a small notice (ShowSmall)
HWND g_hwnd = nullptr; // set once by the window thread, under g_lock

// Lays the box out for the text and puts it near the top of the game's window, in the middle.
void Place(HWND hwnd, const std::wstring& text, bool hint, bool small = false) {
    HDC dc = GetDC(hwnd);
    HFONT font = small && g_small_font != nullptr ? g_small_font
                                                  : reinterpret_cast<HFONT>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    HGDIOBJ old = SelectObject(dc, font);
    RECT measure{0, 0, 2000, 0};
    DrawTextW(dc, text.c_str(), -1, &measure, DT_CALCRECT | DT_NOPREFIX);
    SelectObject(dc, old);
    ReleaseDC(hwnd, dc);
    const int width = measure.right + (small ? 24 : 48), height = measure.bottom + (small ? 12 : 28);
    RECT game{0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN)};
    if (const HWND owner = static_cast<HWND>(Window::Handle()); owner != nullptr) {
        GetWindowRect(owner, &game);
    }
    // A hint sits at the bottom left, on the line of the game's own button prompts ("Back" sits at
    // the bottom right of the OPTIONS page); a notice at the top left, under the game's own meter
    // (owner, 26/11/2026: not in the middle of the picture, where it was until then).
    const int game_width = game.right - game.left, game_height = game.bottom - game.top;
    // A small notice: at the top right, under the FPS meter (owner, 08/12/2026: "pequeno em algum canto").
    const int x = small ? game.right - game_width * 15 / 1000 - width : game.left + game_width * 68 / 1000;
    const int y = small  ? game.top + game_height * 60 / 1000
                  : hint ? game.top + game_height * 873 / 1000
                         : game.top + game_height * 250 / 1000;
    LOG_INFO("host.notice", "%s shown at %d,%d (%dx%d) of the game's window, which is %dx%d", hint ? "hint" : "notice",
             x - game.left, y - game.top, width, height, game_width, game_height);
    SetWindowPos(hwnd, HWND_TOPMOST, x, y, width, height, SWP_NOACTIVATE | SWP_SHOWWINDOW);
    HRGN round = CreateRoundRectRgn(0, 0, width + 1, height + 1, small ? 8 : 14, small ? 8 : 14);
    SetWindowRgn(hwnd, round, TRUE); // the window owns the region from here
    InvalidateRect(hwnd, nullptr, TRUE);
}

LRESULT CALLBACK NoticeProc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam) {
    switch (message) {
    case kMessageShow: {
        std::wstring text;
        unsigned ms = 2500;
        bool small = false;
        {
            std::lock_guard guard(g_lock);
            text = g_text;
            ms = g_milliseconds;
            small = g_small;
        }
        if (small && g_wanted && !g_shown_small) {
            return 0; // a notice or a hint is shown: the small one gives way
        }
        g_shown_small = small;
        SetWindowTextW(hwnd, text.c_str());
        // Asked for while the game was in front, but shown a moment later: if another program
        // came in front in between, it stays put away and the focus timer shows it with the game.
        if (Window::Focused() || Config::Get().notice_at != 0) {
            Place(hwnd, text, ms == 0, small);
        }
        if (ms != 0) {
            SetTimer(hwnd, kHideTimer, ms, nullptr);
        } else {
            KillTimer(hwnd, kHideTimer);
        }
        // It belongs to the game's window: while another program is in front it is put away, and
        // comes back with the game (a hint has no time limit, and stayed over the owner's browser:
        // 26/11/2026).
        g_wanted = true;
        g_hint = ms == 0;
        SetTimer(hwnd, kFocusTimer, 150, nullptr);
        return 0;
    }
    case kMessageHide:
        KillTimer(hwnd, kHideTimer);
        KillTimer(hwnd, kFocusTimer);
        g_wanted = false;
        ShowWindow(hwnd, SW_HIDE);
        return 0;
    case WM_TIMER:
        if (wparam == kHideTimer) {
            KillTimer(hwnd, kHideTimer);
            KillTimer(hwnd, kFocusTimer);
            g_wanted = false;
            ShowWindow(hwnd, SW_HIDE);
        } else if (wparam == kFocusTimer && g_wanted && Config::Get().notice_at == 0) {
            const bool in_front = Window::Focused();
            if (!in_front && IsWindowVisible(hwnd)) {
                ShowWindow(hwnd, SW_HIDE);
            } else if (in_front && !IsWindowVisible(hwnd)) {
                wchar_t shown[512];
                GetWindowTextW(hwnd, shown, static_cast<int>(std::size(shown)));
                Place(hwnd, shown, g_hint, g_shown_small); // where the game's window is now
            }
        }
        return 0;
    case WM_MOUSEACTIVATE:
        return MA_NOACTIVATE; // a click on it never takes the game's focus
    case WM_NCHITTEST:
        return HTTRANSPARENT;
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        PAINTSTRUCT paint;
        HDC dc = BeginPaint(hwnd, &paint);
        RECT area;
        GetClientRect(hwnd, &area);
        HBRUSH back = CreateSolidBrush(RGB(20, 20, 24));
        FillRect(dc, &area, back);
        DeleteObject(back);
        wchar_t text[512];
        GetWindowTextW(hwnd, text, static_cast<int>(std::size(text)));
        HGDIOBJ old = SelectObject(dc, g_shown_small && g_small_font != nullptr
                                           ? g_small_font
                                           : reinterpret_cast<HFONT>(GetWindowLongPtrW(hwnd, GWLP_USERDATA)));
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, RGB(255, 255, 255));
        const int pad_x = g_shown_small ? 12 : 24, pad_y = g_shown_small ? 6 : 14;
        RECT inside{area.left + pad_x, area.top + pad_y, area.right - pad_x, area.bottom - pad_y};
        DrawTextW(dc, text, -1, &inside, DT_CENTER | DT_NOPREFIX);
        SelectObject(dc, old);
        EndPaint(hwnd, &paint);
        return 0;
    }
    default:
        break;
    }
    return DefWindowProcW(hwnd, message, wparam, lparam);
}

DWORD WINAPI NoticeThread(void*) {
    SetThreadDescription(GetCurrentThread(), L"notice");
    const HINSTANCE instance = GetModuleHandleW(nullptr);
    WNDCLASSEXW window_class{};
    window_class.cbSize = sizeof(window_class);
    window_class.lpfnWndProc = &NoticeProc;
    window_class.hInstance = instance;
    window_class.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512));
    window_class.lpszClassName = kClassName;
    RegisterClassExW(&window_class);
    // Never activated, not in the taskbar, over everything (also a fullscreen game window), and
    // clicks go through it to whatever is below (layered + transparent: HTTRANSPARENT alone only
    // passes them to windows of the same thread).
    const HWND hwnd = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_LAYERED |
                                          WS_EX_TRANSPARENT,
                                      kClassName, L"", WS_POPUP, 0, 0, 10, 10, nullptr, nullptr, instance, nullptr);
    if (hwnd != nullptr) {
        SetLayeredWindowAttributes(hwnd, 0, 255, LWA_ALPHA);
    }
    if (hwnd != nullptr) {
        LOGFONTW look{};
        look.lfHeight = -24;
        look.lfWeight = FW_SEMIBOLD;
        look.lfQuality = CLEARTYPE_QUALITY;
        wcscpy_s(look.lfFaceName, L"Bahnschrift SemiBold");
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(CreateFontIndirectW(&look)));
        look.lfHeight = -15;
        g_small_font = CreateFontIndirectW(&look);
    }
    {
        std::lock_guard guard(g_lock);
        g_hwnd = hwnd;
        if (hwnd != nullptr && g_pending) { // asked for before the window was there
            PostMessageW(hwnd, kMessageShow, 0, 0);
        }
        g_pending = false;
    }
    if (hwnd == nullptr) {
        return 1;
    }
    MSG message;
    while (GetMessageW(&message, nullptr, 0, 0) > 0) {
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
    return 0;
}

// The window's thread, started once; nobody waits for it (the first notice comes from the game's
// controller read, which holds the device lock: review of 21/11/2026).
void Start() {
    static std::once_flag started;
    std::call_once(started, [] {
        if (const HANDLE thread = CreateThread(nullptr, 0, &NoticeThread, nullptr, 0, nullptr); thread != nullptr) {
            CloseHandle(thread);
        }
    });
}

} // namespace

namespace {
void ShowAny(const wchar_t* text, unsigned milliseconds, bool small) {
    // Only over the game: not while another program is in front.
    // (notice_at: a test run's window is not in front, and its notice is shown all the same.)
    if (text == nullptr || (!Window::Focused() && Config::Get().notice_at == 0)) {
        return;
    }
    Start();
    std::lock_guard guard(g_lock);
    g_text = text;
    g_milliseconds = milliseconds;
    g_small = small;
    if (g_hwnd == nullptr) {
        g_pending = true; // the window thread shows it once its window is there
        return;
    }
    // Posted: the caller (a game thread reading the controller) never waits for the window.
    PostMessageW(g_hwnd, kMessageShow, 0, 0);
}
} // namespace

void Show(const wchar_t* text, unsigned milliseconds) {
    ShowAny(text, milliseconds, false);
}

void ShowSmall(const wchar_t* text, unsigned milliseconds) {
    ShowAny(text, milliseconds == 0 ? 2500 : milliseconds, true);
}

void ShowHint(const wchar_t* text) {
    Show(text, 0);
}

void HideHint() {
    std::lock_guard guard(g_lock);
    g_pending = false;
    if (g_hwnd != nullptr) {
        PostMessageW(g_hwnd, kMessageHide, 0, 0);
    }
}

} // namespace Host::Notice
