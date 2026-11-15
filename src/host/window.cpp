// SPDX-License-Identifier: GPL-3.0-or-later
#include "host/window.h"

#include <algorithm>
#include <vector>

#include <windows.h>

#include "base/log.h"
#include "core/runtime.h"

namespace Host::Window {
namespace {

constexpr const wchar_t* kClassName = L"SecondSonNativeWindow";
constexpr const char* kLog = "window";

struct Request {
    u32 display;
    u32 width;
    u32 height;
    HANDLE ready;
    HWND hwnd;
    DWORD error;
};

constexpr UINT kMessageSetTitle = WM_APP + 1;

HWND g_hwnd = nullptr;
SRWLOCK g_title_lock = SRWLOCK_INIT;
wchar_t g_title[256] = L"";

BOOL CALLBACK CollectMonitor(HMONITOR monitor, HDC, LPRECT, LPARAM parameter) {
    MONITORINFO info{};
    info.cbSize = sizeof(info);
    if (GetMonitorInfoW(monitor, &info)) {
        reinterpret_cast<std::vector<MONITORINFO>*>(parameter)->push_back(info);
    }
    return TRUE;
}

// The area of the chosen screen: 0 = primary, n = n-th from the left; the primary one when there
// is no such screen.
RECT DisplayArea(u32 display) {
    std::vector<MONITORINFO> monitors;
    EnumDisplayMonitors(nullptr, nullptr, &CollectMonitor, reinterpret_cast<LPARAM>(&monitors));
    std::sort(monitors.begin(), monitors.end(), [](const MONITORINFO& a, const MONITORINFO& b) {
        return a.rcMonitor.left < b.rcMonitor.left;
    });
    if (display >= 1 && display <= monitors.size()) {
        return monitors[display - 1].rcWork;
    }
    for (const MONITORINFO& monitor : monitors) {
        if (monitor.dwFlags & MONITORINFOF_PRIMARY) {
            return monitor.rcWork;
        }
    }
    return RECT{0, 0, 1920, 1080};
}

LRESULT CALLBACK WindowProc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam) {
    switch (message) {
    case WM_CLOSE:
        Runtime::Shutdown(0, "the window was closed");
    case WM_ERASEBKGND:
        return 1; // the picture comes from Vulkan
    case kMessageSetTitle: {
        wchar_t title[256];
        AcquireSRWLockShared(&g_title_lock);
        wcscpy_s(title, g_title);
        ReleaseSRWLockShared(&g_title_lock);
        SetWindowTextW(hwnd, title);
        return 0;
    }
    default:
        return DefWindowProcW(hwnd, message, wparam, lparam);
    }
}

DWORD WINAPI WindowThread(void* parameter) {
    Request* request = static_cast<Request*>(parameter);
    SetThreadDescription(GetCurrentThread(), L"window");
    const HINSTANCE instance = GetModuleHandleW(nullptr);

    WNDCLASSEXW window_class{};
    window_class.cbSize = sizeof(window_class);
    window_class.lpfnWndProc = &WindowProc;
    window_class.hInstance = instance;
    window_class.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512)); // the standard arrow
    window_class.lpszClassName = kClassName;
    RegisterClassExW(&window_class);

    const DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
    RECT frame{0, 0, static_cast<LONG>(request->width), static_cast<LONG>(request->height)};
    AdjustWindowRectEx(&frame, style, FALSE, 0);
    const int outer_width = frame.right - frame.left;
    const int outer_height = frame.bottom - frame.top;
    const RECT area = DisplayArea(request->display);
    const int x = area.left + ((area.right - area.left) - outer_width) / 2;
    const int y = area.top + ((area.bottom - area.top) - outer_height) / 2;

    const HWND hwnd = CreateWindowExW(0, kClassName, L"Second Son Native", style, x, y, outer_width,
                                      outer_height, nullptr, nullptr, instance, nullptr);
    request->hwnd = hwnd;
    request->error = hwnd == nullptr ? GetLastError() : 0;
    if (hwnd != nullptr) {
        g_hwnd = hwnd;
        // Shown without activating: whoever is typing in another window keeps the keyboard.
        ShowWindow(hwnd, SW_SHOWNOACTIVATE);
    }
    SetEvent(request->ready); // `request` must not be touched after this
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

} // namespace

bool Create(u32 display, u32 width, u32 height, Info* out, std::string* error) {
    // Sizes below are real pixels on every screen, whatever its scaling.
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

    Request request{display, width, height, CreateEventW(nullptr, TRUE, FALSE, nullptr), nullptr,
                    0};
    const HANDLE thread = CreateThread(nullptr, 0, &WindowThread, &request, 0, nullptr);
    if (thread == nullptr || request.ready == nullptr) {
        if (error != nullptr) {
            *error = "the window thread could not be created";
        }
        return false;
    }
    WaitForSingleObject(request.ready, INFINITE);
    CloseHandle(request.ready);
    CloseHandle(thread);
    if (request.hwnd == nullptr) {
        if (error != nullptr) {
            *error = "CreateWindowEx failed with error " + std::to_string(request.error);
        }
        return false;
    }
    RECT client{};
    GetClientRect(request.hwnd, &client);
    out->hwnd = request.hwnd;
    out->hinstance = GetModuleHandleW(nullptr);
    out->width = static_cast<u32>(client.right - client.left);
    out->height = static_cast<u32>(client.bottom - client.top);
    LOG_INFO(kLog, "window of %ux%u pixels on display %u", out->width, out->height, display);
    return true;
}

void SetTitle(const wchar_t* title) {
    if (g_hwnd == nullptr || title == nullptr) {
        return;
    }
    AcquireSRWLockExclusive(&g_title_lock);
    wcsncpy_s(g_title, title, _TRUNCATE);
    ReleaseSRWLockExclusive(&g_title_lock);
    // Posted, not sent: the caller never waits for the window thread.
    PostMessageW(g_hwnd, kMessageSetTitle, 0, 0);
}

bool Minimized() {
    return g_hwnd != nullptr && IsIconic(g_hwnd) != 0;
}

bool Focused() {
    return g_hwnd != nullptr && GetForegroundWindow() == g_hwnd;
}

} // namespace Host::Window
