// SPDX-License-Identifier: GPL-3.0-or-later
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
constexpr UINT_PTR kHideTimer = 1;

std::mutex g_lock;
std::wstring g_text;
unsigned g_milliseconds = 2500; // 0: a hint (no time limit, near the bottom)
HWND g_hwnd = nullptr;
HANDLE g_ready = nullptr;

// Lays the box out for the text and puts it near the top of the game's window, in the middle.
void Place(HWND hwnd, const std::wstring& text, bool hint) {
    HDC dc = GetDC(hwnd);
    HFONT font = reinterpret_cast<HFONT>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    HGDIOBJ old = SelectObject(dc, font);
    RECT measure{0, 0, 2000, 0};
    DrawTextW(dc, text.c_str(), -1, &measure, DT_CALCRECT | DT_NOPREFIX);
    SelectObject(dc, old);
    ReleaseDC(hwnd, dc);
    const int width = measure.right + 48, height = measure.bottom + 28;
    RECT game{0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN)};
    if (const HWND owner = static_cast<HWND>(Window::Handle()); owner != nullptr) {
        GetWindowRect(owner, &game);
    }
    const int x = game.left + ((game.right - game.left) - width) / 2;
    const int y = hint ? game.bottom - (game.bottom - game.top) / 6 - height : game.top + (game.bottom - game.top) / 8;
    SetWindowPos(hwnd, HWND_TOPMOST, x, y, width, height, SWP_NOACTIVATE | SWP_SHOWWINDOW);
    HRGN round = CreateRoundRectRgn(0, 0, width + 1, height + 1, 14, 14);
    SetWindowRgn(hwnd, round, TRUE); // the window owns the region from here
    InvalidateRect(hwnd, nullptr, TRUE);
}

LRESULT CALLBACK NoticeProc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam) {
    switch (message) {
    case kMessageShow: {
        std::wstring text;
        unsigned ms = 2500;
        {
            std::lock_guard guard(g_lock);
            text = g_text;
            ms = g_milliseconds;
        }
        SetWindowTextW(hwnd, text.c_str());
        Place(hwnd, text, ms == 0);
        if (ms != 0) {
            SetTimer(hwnd, kHideTimer, ms, nullptr);
        } else {
            KillTimer(hwnd, kHideTimer);
        }
        return 0;
    }
    case kMessageHide:
        KillTimer(hwnd, kHideTimer);
        ShowWindow(hwnd, SW_HIDE);
        return 0;
    case WM_TIMER:
        if (wparam == kHideTimer) {
            KillTimer(hwnd, kHideTimer);
            ShowWindow(hwnd, SW_HIDE);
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
        HGDIOBJ old = SelectObject(dc, reinterpret_cast<HFONT>(GetWindowLongPtrW(hwnd, GWLP_USERDATA)));
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, RGB(255, 255, 255));
        RECT inside{area.left + 24, area.top + 14, area.right - 24, area.bottom - 14};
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
    // Never activated, not in the taskbar, over everything (also a fullscreen game window).
    const HWND hwnd = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, kClassName, L"", WS_POPUP, 0,
                                      0, 10, 10, nullptr, nullptr, instance, nullptr);
    if (hwnd != nullptr) {
        LOGFONTW look{};
        look.lfHeight = -24;
        look.lfWeight = FW_SEMIBOLD;
        look.lfQuality = CLEARTYPE_QUALITY;
        wcscpy_s(look.lfFaceName, L"Bahnschrift SemiBold");
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(CreateFontIndirectW(&look)));
    }
    g_hwnd = hwnd;
    SetEvent(g_ready);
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

void Start() {
    static std::once_flag started;
    std::call_once(started, [] {
        g_ready = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (const HANDLE thread = CreateThread(nullptr, 0, &NoticeThread, nullptr, 0, nullptr); thread != nullptr) {
            WaitForSingleObject(g_ready, 2000);
            CloseHandle(thread);
        }
    });
}

} // namespace

void Show(const wchar_t* text, unsigned milliseconds) {
    Start();
    if (g_hwnd == nullptr || text == nullptr) {
        return;
    }
    {
        std::lock_guard guard(g_lock);
        g_text = text;
        g_milliseconds = milliseconds;
    }
    // Posted: the caller (a game thread reading the controller) never waits for the window.
    PostMessageW(g_hwnd, kMessageShow, 0, 0);
}

void ShowHint(const wchar_t* text) {
    Show(text, 0);
}

void HideHint() {
    if (g_hwnd != nullptr) {
        PostMessageW(g_hwnd, kMessageHide, 0, 0);
    }
}

} // namespace Host::Notice
