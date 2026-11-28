// SPDX-License-Identifier: GPL-3.0-or-later
#include "host/progress_window.h"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <mutex>
#include <string>

#include "base/log.h"
#include "host/presenter.h"
#include "host/window.h"

namespace Host::ProgressWindow {
namespace {

constexpr const char* kLog = "host.progress";

// The launcher's colours (launcher\SecondSonLauncher\Themes\Theme.xaml), as 0xRRGGBB.
constexpr u32 kBackground = 0x0E0F12; // BgColor
constexpr u32 kCard = 0x191C22;       // CardBrush
constexpr u32 kBorder = 0x2B3038;     // BorderBrush
constexpr u32 kTrack = 0x3A3F47;      // TrackBrush
constexpr u32 kText = 0xECEDEF;       // TextBrush
constexpr u32 kSubText = 0x959BA4;    // SubTextBrush
constexpr u32 kFaint = 0x6B717A;      // FaintTextBrush
// The bar: a blue like the game's good karma, not the launcher's red accent, which reads as an
// error on a bar (owner, 28/11/2026: "azul, verde ou outras cores positivas").
constexpr u32 kAccent = 0x3D9BE9;
constexpr const wchar_t* kGameName = L"inFAMOUS Second Son";
constexpr const wchar_t* kFooter = L"Only on a first start or after an update of the port.";

struct State {
    std::mutex mutex;
    std::wstring text;
    double done = -1;
    std::atomic<bool> open{false};
    std::atomic<u64> painted{0}; // pictures Paint finished
    ULONGLONG opened_at = 0;
};

State& Get() {
    static State state;
    return state;
}

// The picture drawn into, and the fonts at the present size: the presenter's thread only.
struct Canvas {
    HDC dc = nullptr;
    HBITMAP bitmap = nullptr;
    HGDIOBJ first_bitmap = nullptr;
    u32* bits = nullptr;
    u32 width = 0, height = 0;
    int fonts_for = -1; // the scale the fonts were made for (hundredths)
    HFONT title = nullptr, heading = nullptr, percent = nullptr, detail = nullptr, footer = nullptr;
};

Canvas& TheCanvas() {
    static Canvas canvas;
    return canvas;
}

COLORREF Ref(u32 rgb) {
    return RGB((rgb >> 16) & 0xFF, (rgb >> 8) & 0xFF, rgb & 0xFF);
}

// The launcher's fonts when this Windows has them (Windows 11), else the older ones.
const wchar_t* Face(HDC dc, const wchar_t* wanted, const wchar_t* otherwise) {
    LOGFONTW font{};
    font.lfCharSet = DEFAULT_CHARSET;
    wcsncpy_s(font.lfFaceName, wanted, _TRUNCATE);
    bool found = false;
    EnumFontFamiliesExW(
        dc, &font,
        [](const LOGFONTW*, const TEXTMETRICW*, DWORD, LPARAM found_out) -> int {
            *reinterpret_cast<bool*>(found_out) = true;
            return 0;
        },
        reinterpret_cast<LPARAM>(&found), 0);
    return found ? wanted : otherwise;
}

HFONT Font(HDC dc, int pixels, const wchar_t* wanted, const wchar_t* otherwise) {
    return CreateFontW(-std::max(pixels, 8), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_TT_PRECIS,
                       CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, Face(dc, wanted, otherwise));
}

void DropFonts(Canvas& c) {
    for (HFONT* font : {&c.title, &c.heading, &c.percent, &c.detail, &c.footer}) {
        if (*font != nullptr) {
            DeleteObject(*font);
            *font = nullptr;
        }
    }
    c.fonts_for = -1;
}

bool Fit(Canvas& c, u32 width, u32 height) {
    if (c.dc == nullptr) {
        c.dc = CreateCompatibleDC(nullptr);
        if (c.dc == nullptr) {
            return false;
        }
    }
    if (c.bitmap != nullptr && c.width == width && c.height == height) {
        return true;
    }
    if (c.bitmap != nullptr) {
        SelectObject(c.dc, c.first_bitmap);
        DeleteObject(c.bitmap);
        c.bitmap = nullptr;
        c.bits = nullptr;
    }
    BITMAPINFO info{};
    info.bmiHeader.biSize = sizeof(info.bmiHeader);
    info.bmiHeader.biWidth = static_cast<LONG>(width);
    info.bmiHeader.biHeight = -static_cast<LONG>(height); // rows from the top
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    void* bits = nullptr;
    c.bitmap = CreateDIBSection(c.dc, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (c.bitmap == nullptr || bits == nullptr) {
        c.bitmap = nullptr;
        return false;
    }
    c.first_bitmap = SelectObject(c.dc, c.bitmap);
    c.bits = static_cast<u32*>(bits);
    c.width = width;
    c.height = height;
    return true;
}

// A rectangle with round corners, its edge smoothed over a pixel (Windows' own round rectangles
// are not), blended over what is there.
void FillRound(Canvas& c, double x, double y, double w, double h, double radius, u32 rgb) {
    if (w <= 0 || h <= 0) {
        return;
    }
    radius = std::min(radius, std::min(w, h) / 2);
    const int x0 = std::max(0, static_cast<int>(std::floor(x))), x1 = std::min(static_cast<int>(c.width), static_cast<int>(std::ceil(x + w)));
    const int y0 = std::max(0, static_cast<int>(std::floor(y))), y1 = std::min(static_cast<int>(c.height), static_cast<int>(std::ceil(y + h)));
    const double cx = x + w / 2, cy = y + h / 2, half_w = w / 2 - radius, half_h = h / 2 - radius;
    const double r = (rgb >> 16) & 0xFF, g = (rgb >> 8) & 0xFF, b = rgb & 0xFF;
    for (int py = y0; py < y1; ++py) {
        u32* row = c.bits + static_cast<size_t>(py) * c.width;
        for (int px = x0; px < x1; ++px) {
            const double qx = std::fabs(px + 0.5 - cx) - half_w, qy = std::fabs(py + 0.5 - cy) - half_h;
            const double outside = std::hypot(std::max(qx, 0.0), std::max(qy, 0.0)) + std::min(std::max(qx, qy), 0.0) - radius;
            const double cover = std::clamp(0.5 - outside, 0.0, 1.0);
            if (cover <= 0) {
                continue;
            }
            const u32 under = row[px];
            const auto mix = [cover](double top, u32 bottom) {
                return static_cast<u32>(std::lround(top * cover + static_cast<double>(bottom) * (1 - cover)));
            };
            row[px] = (mix(r, (under >> 16) & 0xFF) << 16) | (mix(g, (under >> 8) & 0xFF) << 8) | mix(b, under & 0xFF);
        }
    }
}

void Text(Canvas& c, HFONT font, u32 rgb, const std::wstring& text, RECT place, UINT how) {
    SelectObject(c.dc, font);
    SetTextColor(c.dc, Ref(rgb));
    DrawTextW(c.dc, text.c_str(), static_cast<int>(text.size()), &place,
              how | DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_END_ELLIPSIS);
}

} // namespace

void Open(const std::wstring&) {
    State& state = Get();
    if (Window::Handle() == nullptr || state.open.load()) {
        return;
    }
    state.opened_at = GetTickCount64();
    state.open.store(true, std::memory_order_release);
    LOG_INFO(kLog, "the progress screen opens in the game's window");
}

void Set(const std::wstring& text, double done) {
    State& state = Get();
    std::lock_guard guard(state.mutex);
    state.text = text;
    state.done = done;
}

void Close() {
    State& state = Get();
    if (!state.open.load(std::memory_order_acquire)) {
        return;
    }
    // The window keeps the last picture of the screen until the game's first frame replaces it:
    // that picture says so (two pictures drawn after the change make sure one has it; not longer
    // than half a second, as when the window is minimised and nothing is drawn).
    Set(L"Starting the game", 1.0);
    const u64 before = state.painted.load(std::memory_order_acquire);
    for (int waited = 0; waited < 50 && state.painted.load(std::memory_order_acquire) < before + 2; ++waited) {
        Sleep(10);
    }
    state.open.store(false, std::memory_order_release);
    Presenter::StopProgress(); // the presenter's last picture of it is done: the window is the renderer's
    LOG_INFO(kLog, "the progress screen closes after %.1f s", static_cast<double>(GetTickCount64() - state.opened_at) / 1000.0);
}

bool Shown() {
    return Get().open.load(std::memory_order_acquire);
}

void Paint(u32* pixels, u32 width, u32 height, bool red_first) {
    Canvas& c = TheCanvas();
    if (pixels == nullptr || width == 0 || height == 0) {
        return;
    }
    if (!Fit(c, width, height)) {
        std::fill(pixels, pixels + static_cast<size_t>(width) * height, 0xFF000000u | kBackground);
        return;
    }
    State& state = Get();
    std::wstring text;
    double done;
    {
        std::lock_guard guard(state.mutex);
        text = state.text;
        done = state.done;
    }
    // "What is done: the counts" -> a heading and a line under the bar.
    std::wstring heading = text, detail;
    if (const size_t colon = text.find(L": "); colon != std::wstring::npos) {
        heading = text.substr(0, colon);
        detail = text.substr(colon + 2);
    }

    // Sizes: as drawn at 1280x720, scaled with the window (the grid of 4 and 8 of the standard).
    const double s = std::clamp(std::min(width / 1280.0, height / 720.0), 0.5, 3.0);
    const auto px = [s](double at_720) { return static_cast<int>(std::lround(at_720 * s)); };
    if (c.fonts_for != static_cast<int>(std::lround(s * 100))) {
        DropFonts(c);
        c.title = Font(c.dc, px(32), L"Bahnschrift Light", L"Segoe UI Light");
        c.heading = Font(c.dc, px(16), L"Segoe UI Variable Text Semibold", L"Segoe UI Semibold");
        c.percent = Font(c.dc, px(16), L"Bahnschrift SemiBold", L"Segoe UI Semibold");
        c.detail = Font(c.dc, px(13), L"Segoe UI Variable Text", L"Segoe UI");
        c.footer = Font(c.dc, px(12), L"Segoe UI Variable Text", L"Segoe UI");
        c.fonts_for = static_cast<int>(std::lround(s * 100));
    }
    std::fill(c.bits, c.bits + static_cast<size_t>(width) * height, kBackground);

    const int title_line = px(44), heading_line = px(24), detail_line = px(20), footer_line = px(18);
    const int pad = px(24), border = std::max(1, px(1));
    const int card_w = std::min(px(560), static_cast<int>(width) - 2 * px(24));
    const int bar_h = std::max(4, px(6));
    const int card_h = pad + heading_line + px(12) + bar_h + px(12) + detail_line + pad;
    const int group_h = title_line + px(16) + card_h + px(16) + footer_line;
    const int top = (static_cast<int>(height) - group_h) / 2;
    const int card_x = (static_cast<int>(width) - card_w) / 2, card_y = top + title_line + px(16);
    const double radius = px(16);
    FillRound(c, card_x, card_y, card_w, card_h, radius, kBorder);
    FillRound(c, card_x + border, card_y + border, card_w - 2 * border, card_h - 2 * border, radius - border, kCard);
    const int bar_x = card_x + pad, bar_w = card_w - 2 * pad;
    const int bar_y = card_y + pad + heading_line + px(12);
    FillRound(c, bar_x, bar_y, bar_w, bar_h, bar_h / 2.0, kTrack);
    std::wstring percent;
    if (done >= 0) {
        const double part = std::min(done, 1.0);
        if (part > 0) {
            FillRound(c, bar_x, bar_y, std::max<double>(bar_h, bar_w * part), bar_h, bar_h / 2.0, kAccent);
        }
        percent = std::to_wstring(static_cast<int>(part * 100)) + L"%";
    } else {
        // Not known how far: a piece of the bar going across, once every 1.6 seconds.
        const double t = static_cast<double>(GetTickCount64() % 1600) / 1600.0, piece = bar_w * 0.28;
        const double from = std::max(0.0, -piece + (bar_w + piece) * t);
        const double to = std::min<double>(bar_w, -piece + (bar_w + piece) * t + piece);
        if (to - from > 1) {
            FillRound(c, bar_x + from, bar_y, to - from, bar_h, bar_h / 2.0, kAccent);
        }
    }

    GdiFlush(); // the shapes are in the picture before Windows draws the letters over them
    SetBkMode(c.dc, TRANSPARENT);
    Text(c, c.title, kText, kGameName, RECT{0, top, static_cast<LONG>(width), top + title_line}, DT_CENTER);
    SelectObject(c.dc, c.percent);
    SIZE percent_size{};
    GetTextExtentPoint32W(c.dc, percent.c_str(), static_cast<int>(percent.size()), &percent_size);
    const int line_y = card_y + pad;
    Text(c, c.percent, kText, percent, RECT{bar_x, line_y, bar_x + bar_w, line_y + heading_line}, DT_RIGHT);
    Text(c, c.heading, kText, heading,
         RECT{bar_x, line_y, bar_x + bar_w - (percent.empty() ? 0 : percent_size.cx + px(16)), line_y + heading_line},
         DT_LEFT);
    const int detail_y = bar_y + bar_h + px(12);
    Text(c, c.detail, kSubText, detail, RECT{bar_x, detail_y, bar_x + bar_w, detail_y + detail_line}, DT_LEFT);
    const int footer_y = card_y + card_h + px(16);
    Text(c, c.footer, kFaint, kFooter, RECT{0, footer_y, static_cast<LONG>(width), footer_y + footer_line}, DT_CENTER);
    GdiFlush();

    const size_t count = static_cast<size_t>(width) * height;
    for (size_t i = 0; i < count; ++i) {
        const u32 pixel = c.bits[i];
        pixels[i] = 0xFF000000u | (red_first ? ((pixel & 0xFF) << 16) | (pixel & 0xFF00) | ((pixel >> 16) & 0xFF)
                                             : (pixel & 0xFFFFFF));
    }
    state.painted.fetch_add(1, std::memory_order_acq_rel);
}

} // namespace Host::ProgressWindow
