// SPDX-License-Identifier: GPL-3.0-or-later
#include "host/progress_window.h"

#include <windows.h>

#include <mutex>
#include <string>
#include <thread>

#include "base/log.h"
#include "host/window.h"

namespace Host::ProgressWindow {
namespace {

constexpr const char* kLog = "host.progress";
constexpr UINT_PTR kRedrawTimer = 1;
constexpr UINT kCloseMessage = WM_APP + 1; // from Close(): only the window's thread may destroy it
constexpr int kWidth = 560, kHeight = 130, kMargin = 16, kBarHeight = 22;

struct Shown {
    std::mutex mutex;
    std::wstring title, text;
    double done = -1;
    std::thread thread;
    HWND window = nullptr; // set by the window's thread (null: it could not be made)
    bool made = false;     // ... once it tried
    bool open = false;
};

Shown& Get() {
    static Shown shown;
    return shown;
}

void Paint(HWND window) {
    Shown& shown = Get();
    std::wstring text;
    double done;
    {
        std::lock_guard guard(shown.mutex);
        text = shown.text;
        done = shown.done;
    }
    PAINTSTRUCT paint;
    const HDC dc = BeginPaint(window, &paint);
    RECT client;
    GetClientRect(window, &client);
    FillRect(dc, &client, reinterpret_cast<HBRUSH>(COLOR_BTNFACE + 1));
    const HFONT font = CreateFontW(-18, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                                   CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
    const HGDIOBJ old = SelectObject(dc, font);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, GetSysColor(COLOR_BTNTEXT));
    RECT text_place{kMargin, kMargin, client.right - kMargin, client.bottom - kMargin - kBarHeight - 8};
    DrawTextW(dc, text.c_str(), static_cast<int>(text.size()), &text_place, DT_LEFT | DT_WORDBREAK | DT_NOPREFIX);
    SelectObject(dc, old);
    DeleteObject(font);
    if (done >= 0) {
        const RECT bar{kMargin, client.bottom - kMargin - kBarHeight, client.right - kMargin, client.bottom - kMargin};
        FrameRect(dc, &bar, GetSysColorBrush(COLOR_BTNSHADOW));
        RECT filled{bar.left + 1, bar.top + 1, bar.right - 1, bar.bottom - 1};
        const double part = done > 1 ? 1 : done;
        filled.right = filled.left + static_cast<LONG>((filled.right - filled.left) * part);
        FillRect(dc, &filled, GetSysColorBrush(COLOR_HIGHLIGHT));
    }
    EndPaint(window, &paint);
}

LRESULT CALLBACK Procedure(HWND window, UINT message, WPARAM w, LPARAM l) {
    switch (message) {
    case WM_TIMER:
        if (w == kRedrawTimer) {
            InvalidateRect(window, nullptr, FALSE);
        }
        return 0;
    case WM_PAINT:
        Paint(window);
        return 0;
    case WM_ERASEBKGND:
        return 1; // WM_PAINT fills it all
    case WM_CLOSE:
        return 0; // only Close() ends it
    case kCloseMessage:
        DestroyWindow(window);
        return 0;
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    default:
        return DefWindowProcW(window, message, w, l);
    }
}

void Run(std::wstring title) {
    const HINSTANCE instance = GetModuleHandleW(nullptr);
    static std::once_flag once;
    std::call_once(once, [instance] {
        WNDCLASSEXW c{sizeof(c)};
        c.lpfnWndProc = &Procedure;
        c.hInstance = instance;
        c.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32514)); // the hourglass (IDC_WAIT)
        c.lpszClassName = L"SecondSonNativeProgress";
        RegisterClassExW(&c);
    });
    RECT size{0, 0, kWidth, kHeight};
    const DWORD style = WS_POPUP | WS_CAPTION;
    const DWORD extended = WS_EX_DLGMODALFRAME | WS_EX_TOPMOST;
    AdjustWindowRectEx(&size, style, FALSE, extended);
    const int width = size.right - size.left, height = size.bottom - size.top;
    // Over the middle of the game's window.
    const HWND owner = static_cast<HWND>(Window::Handle());
    RECT area{0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN)};
    if (owner != nullptr) {
        GetWindowRect(owner, &area);
    }
    const HWND window = CreateWindowExW(extended, L"SecondSonNativeProgress", title.c_str(), style,
                                        (area.left + area.right - width) / 2, (area.top + area.bottom - height) / 2,
                                        width, height, owner, nullptr, instance, nullptr);
    Shown& shown = Get();
    {
        std::lock_guard guard(shown.mutex);
        shown.window = window;
        shown.made = true;
    }
    if (window == nullptr) {
        LOG_WARN(kLog, "the progress window could not be made (error %lu): the log says how far it is", GetLastError());
        return;
    }
    ShowWindow(window, SW_SHOWNOACTIVATE); // the keyboard stays where it was
    SetTimer(window, kRedrawTimer, 100, nullptr);
    MSG message;
    while (GetMessageW(&message, nullptr, 0, 0) > 0) {
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
}

} // namespace

void Open(const std::wstring& title) {
    Shown& shown = Get();
    std::lock_guard guard(shown.mutex);
    if (shown.open || Window::Handle() == nullptr) {
        return;
    }
    shown.open = true;
    shown.title = title;
    shown.window = nullptr;
    shown.made = false;
    shown.thread = std::thread(&Run, title);
}

void Set(const std::wstring& text, double done) {
    Shown& shown = Get();
    std::lock_guard guard(shown.mutex);
    shown.text = text;
    shown.done = done;
}

void Close() {
    Shown& shown = Get();
    std::thread thread;
    {
        std::lock_guard guard(shown.mutex);
        if (!shown.open) {
            return;
        }
        shown.open = false;
        thread = std::move(shown.thread);
    }
    // The window may not be made yet: wait for its thread to have tried.
    for (;;) {
        bool made;
        HWND window;
        {
            std::lock_guard guard(shown.mutex);
            made = shown.made;
            window = shown.window;
        }
        if (made) {
            if (window != nullptr) {
                PostMessageW(window, kCloseMessage, 0, 0);
            }
            break;
        }
        Sleep(10);
    }
    thread.join();
}

} // namespace Host::ProgressWindow
