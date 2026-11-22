// SPDX-License-Identifier: GPL-3.0-or-later
#include "host/window.h"

#include <algorithm>
#include <atomic>
#include <vector>

#include <windows.h>

#include "base/log.h"
#include "core/debug_moment.h"
#include "core/runtime.h"
#include "host/controls_window.h"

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
constexpr UINT kMessageHoldMouse = WM_APP + 2; // HoldMouseAgain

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
// The screen's usable area (without the taskbar), or with `whole` all of it.
RECT DisplayArea(u32 display, bool whole = false) {
    std::vector<MONITORINFO> monitors;
    EnumDisplayMonitors(nullptr, nullptr, &CollectMonitor, reinterpret_cast<LPARAM>(&monitors));
    std::sort(monitors.begin(), monitors.end(), [](const MONITORINFO& a, const MONITORINFO& b) {
        return a.rcMonitor.left < b.rcMonitor.left;
    });
    if (display >= 1 && display <= monitors.size()) {
        return whole ? monitors[display - 1].rcMonitor : monitors[display - 1].rcWork;
    }
    for (const MONITORINFO& monitor : monitors) {
        if (monitor.dwFlags & MONITORINFOF_PRIMARY) {
            return whole ? monitor.rcMonitor : monitor.rcWork;
        }
    }
    return RECT{0, 0, 1920, 1080};
}

// The mouse, for looking around: a click in the window takes it (hidden, kept inside the
// window, its movement read raw); Alt (in a window, not in fullscreen), or the window losing the
// focus (to the controls window of F1 too), gives it back.
std::atomic<s32> g_mouse_dx{0}, g_mouse_dy{0};
// The wheel, in Windows' units (WHEEL_DELTA = one notch, forward positive): it counts whenever the
// window has the focus, held or not (it zooms the map in the pause menu).
std::atomic<s32> g_mouse_wheel{0};
std::atomic<u32> g_mouse_buttons{0}; // by Gamepad::MouseButton: bit 0 left, 1 right, 2 middle, 3 and 4 the side ones
std::atomic<bool> g_mouse_held{false};
bool g_hold_on_focus = false; // HoldMouseAgain came while another window had the focus (the window's thread only)

void HoldMouse(HWND hwnd, bool hold) {
    if (hold == g_mouse_held.load()) {
        return;
    }
    g_mouse_held = hold;
    if (hold) {
        RECT area;
        GetClientRect(hwnd, &area);
        MapWindowPoints(hwnd, nullptr, reinterpret_cast<POINT*>(&area), 2);
        ClipCursor(&area);
        while (ShowCursor(FALSE) >= 0) {
        }
    } else {
        ClipCursor(nullptr);
        while (ShowCursor(TRUE) < 0) {
        }
        g_mouse_buttons = 0;
    }
}

LRESULT CALLBACK WindowProc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam) {
    switch (message) {
    case WM_LBUTTONDOWN:
        if (!g_mouse_held) {
            if (ControlsWindow::IsOpen()) {
                ControlsWindow::Open(false); // the mouse stays free while the controls window is open
                return 0;
            }
            HoldMouse(hwnd, true);
            return 0; // the click that takes the mouse is not a shot
        }
        break;
    case WM_KEYDOWN:
        if (wparam == VK_F8 && (lparam & (1 << 30)) == 0 && Config::Get().moment_report &&
            DebugMoment::Request()) {
            return 0;
        }
        // F1: the controls window (host/controls_window.h); it takes the mouse back when it closes
        // if the window held it.
        if (wparam == VK_F1 && (lparam & (1 << 30)) == 0) {
            ControlsWindow::Open(g_mouse_held.load());
            return 0;
        }
        break;
    case WM_SETFOCUS:
        if (g_hold_on_focus) {
            g_hold_on_focus = false;
            HoldMouse(hwnd, true);
        }
        break;
    case WM_SYSKEYDOWN:
    case WM_SYSKEYUP:
        if (wparam == VK_MENU) {
            // In a window, Alt gives the mouse back. In fullscreen it does not: there it took the
            // player out of the game (owner, 21/11/2026); Alt+Tab or the Windows key still do,
            // since the window then loses the focus.
            if (message == WM_SYSKEYDOWN && !Config::Get().fullscreen) {
                HoldMouse(hwnd, false);
            }
            return 0; // Alt alone would open the window menu and stop the game's keys
        }
        break;
    case WM_SYSCOMMAND:
        if ((wparam & 0xFFF0) == SC_KEYMENU) {
            return 0; // Alt never opens the window menu (the fullscreen window left the screen: owner, 21/11/2026)
        }
        break;
    case WM_KILLFOCUS:
        HoldMouse(hwnd, false);
        break;
    case WM_INPUT: {
        // Raw input reaches the window only while it is in front (it is registered without
        // RIDEV_INPUTSINK), so the wheel read here is the focused window's, held or not.
        RAWINPUT input;
        UINT size = sizeof(input);
        if (GetRawInputData(reinterpret_cast<HRAWINPUT>(lparam), RID_INPUT, &input, &size,
                            sizeof(RAWINPUTHEADER)) != static_cast<UINT>(-1) &&
            input.header.dwType == RIM_TYPEMOUSE) {
            const RAWMOUSE& mouse = input.data.mouse;
            if ((mouse.usButtonFlags & RI_MOUSE_WHEEL) != 0) {
                g_mouse_wheel += static_cast<SHORT>(mouse.usButtonData); // signed: forward is positive
            }
            if (g_mouse_held) {
                if ((mouse.usFlags & MOUSE_MOVE_ABSOLUTE) == 0) {
                    g_mouse_dx += mouse.lLastX;
                    g_mouse_dy += mouse.lLastY;
                }
                static constexpr USHORT kFlags[5][2] = {
                    {RI_MOUSE_LEFT_BUTTON_DOWN, RI_MOUSE_LEFT_BUTTON_UP},
                    {RI_MOUSE_RIGHT_BUTTON_DOWN, RI_MOUSE_RIGHT_BUTTON_UP},
                    {RI_MOUSE_MIDDLE_BUTTON_DOWN, RI_MOUSE_MIDDLE_BUTTON_UP},
                    {RI_MOUSE_BUTTON_4_DOWN, RI_MOUSE_BUTTON_4_UP},
                    {RI_MOUSE_BUTTON_5_DOWN, RI_MOUSE_BUTTON_5_UP}};
                u32 buttons = g_mouse_buttons;
                for (u32 b = 0; b < 5; ++b) {
                    buttons |= (mouse.usButtonFlags & kFlags[b][0]) ? 1u << b : 0u;
                    buttons &= (mouse.usButtonFlags & kFlags[b][1]) ? ~(1u << b) : ~0u;
                }
                g_mouse_buttons = buttons;
            }
        }
        return DefWindowProcW(hwnd, message, wparam, lparam);
    }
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
    case kMessageHoldMouse:
        // After a window of the port's closed: the focus may not be back yet.
        if (GetForegroundWindow() == hwnd) {
            HoldMouse(hwnd, true);
        } else {
            g_hold_on_focus = true;
        }
        return 0;
    default:
        break;
    }
    return DefWindowProcW(hwnd, message, wparam, lparam); // the cases above that only look go on here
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

    // fullscreen: a window without a border that covers the whole screen (the picture is scaled
    // to it); otherwise a framed window of the asked size in the middle of the screen.
    const bool fullscreen = Config::Get().fullscreen;
    const DWORD style = fullscreen ? WS_POPUP : WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
    RECT frame{0, 0, static_cast<LONG>(request->width), static_cast<LONG>(request->height)};
    AdjustWindowRectEx(&frame, style, FALSE, 0);
    int outer_width = frame.right - frame.left;
    int outer_height = frame.bottom - frame.top;
    const RECT area = DisplayArea(request->display, fullscreen);
    int x = area.left + ((area.right - area.left) - outer_width) / 2;
    int y = area.top + ((area.bottom - area.top) - outer_height) / 2;
    if (fullscreen) {
        x = area.left;
        y = area.top;
        outer_width = area.right - area.left;
        outer_height = area.bottom - area.top;
    }

    const HWND hwnd = CreateWindowExW(0, kClassName, L"Second Son Native", style, x, y, outer_width,
                                      outer_height, nullptr, nullptr, instance, nullptr);
    request->hwnd = hwnd;
    request->error = hwnd == nullptr ? GetLastError() : 0;
    if (hwnd != nullptr) {
        g_hwnd = hwnd;
        // The mouse's raw movement, while the window is in front (for looking around).
        RAWINPUTDEVICE mouse{0x01, 0x02, 0, hwnd};
        RegisterRawInputDevices(&mouse, 1, sizeof(mouse));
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

void* Handle() {
    return g_hwnd;
}

void HoldMouseAgain() {
    if (g_hwnd != nullptr) {
        PostMessageW(g_hwnd, kMessageHoldMouse, 0, 0);
    }
}

void TakeMouse(s32* dx, s32* dy, u32* buttons) {
    *dx = g_mouse_dx.exchange(0);
    *dy = g_mouse_dy.exchange(0);
    *buttons = g_mouse_held ? g_mouse_buttons.load() : 0;
}

s32 TakeWheel() {
    return g_mouse_wheel.exchange(0);
}

} // namespace Host::Window
