// SPDX-License-Identifier: GPL-3.0-or-later
// The port's question window (Host::ChoiceDialog) without the game: opens it with a list or with a
// message, saves a picture of the window alone (PrintWindow) and closes it.
//   choice_dialog_test <list|message|long> <out.bmp> [display number, 1 = the first from the left]
// Build: tools\check.ps1 -Exe out\t\choice_dialog_test.exe src\tests\choice_dialog_test.cpp
//        src\host\choice_dialog.cpp src\base\log.cpp
#include <windows.h>

#include <algorithm>
#include <cstdio>
#include <string>
#include <thread>
#include <vector>

#include "host/choice_dialog.h"
#include "host/gamepad.h"
#include "host/window.h"

namespace {
HWND g_owner = nullptr; // a hidden window on the chosen screen: the question sits over its middle
}

// What the window asks of the rest of the port, as a test gives it.
namespace Host::Window {
bool Focused() { return false; } // never takes the keyboard from whoever is using the PC
void* Handle() { return g_owner; }
} // namespace Host::Window
namespace Host::Gamepad {
void Read(State* out) { *out = State{}; }
} // namespace Host::Gamepad

namespace {

std::vector<RECT> g_screens;
BOOL CALLBACK AddScreen(HMONITOR, HDC, LPRECT area, LPARAM) {
    g_screens.push_back(*area);
    return TRUE;
}

bool SavePicture(HWND window, const wchar_t* path) {
    RECT area;
    GetWindowRect(window, &area);
    const int width = area.right - area.left, height = area.bottom - area.top;
    const HDC screen = GetDC(nullptr);
    const HDC memory = CreateCompatibleDC(screen);
    BITMAPINFO info{};
    info.bmiHeader.biSize = sizeof(info.bmiHeader);
    info.bmiHeader.biWidth = width;
    info.bmiHeader.biHeight = -height;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    void* bits = nullptr;
    const HBITMAP bitmap = CreateDIBSection(screen, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
    const HGDIOBJ before = SelectObject(memory, bitmap);
    const BOOL printed = PrintWindow(window, memory, 2); // PW_RENDERFULLCONTENT
    GdiFlush();
    bool saved = false;
    if (printed && bits != nullptr) {
        BITMAPFILEHEADER file{};
        file.bfType = 0x4D42;
        file.bfOffBits = sizeof(file) + sizeof(info.bmiHeader);
        file.bfSize = file.bfOffBits + static_cast<DWORD>(width) * height * 4;
        std::FILE* out = _wfopen(path, L"wb");
        if (out != nullptr) {
            std::fwrite(&file, sizeof(file), 1, out);
            std::fwrite(&info.bmiHeader, sizeof(info.bmiHeader), 1, out);
            std::fwrite(bits, 4, static_cast<size_t>(width) * height, out);
            std::fclose(out);
            saved = true;
        }
    }
    SelectObject(memory, before);
    DeleteObject(bitmap);
    DeleteDC(memory);
    ReleaseDC(nullptr, screen);
    return saved;
}

} // namespace

int wmain(int argc, wchar_t** argv) {
    if (argc < 3) {
        std::puts("choice_dialog_test <list|message|long> <out.bmp> [display]");
        return 2;
    }
    const std::wstring kind = argv[1];
    const int display = argc > 3 ? _wtoi(argv[3]) : 1;
    EnumDisplayMonitors(nullptr, nullptr, &AddScreen, 0);
    std::sort(g_screens.begin(), g_screens.end(), [](const RECT& a, const RECT& b) { return a.left < b.left; });
    const RECT screen = g_screens.empty() ? RECT{0, 0, 1280, 720}
                                          : g_screens[static_cast<size_t>(std::clamp(display, 1, static_cast<int>(g_screens.size())) - 1)];
    g_owner = CreateWindowExW(WS_EX_TOOLWINDOW, L"STATIC", L"", WS_POPUP, screen.left, screen.top,
                              screen.right - screen.left, screen.bottom - screen.top, nullptr, nullptr,
                              GetModuleHandleW(nullptr), nullptr);
    Host::ChoiceDialog::Question question;
    if (kind == L"list") {
        question.title = L"Second Son - Carregar";
        question.text = L"Escolha o save para carregar.";
        question.items = {L"04/12/2026 18:40   Seattle Center: O Teste", L"04/12/2026 17:12   Prólogo: Bem-vindo a Seattle",
                          L"03/12/2026 23:05   A Caçada", L"03/12/2026 22:41   Perseguir a luz",
                          L"02/12/2026 20:10   Queen Anne", L"02/12/2026 19:02   Lantern District",
                          L"01/12/2026 21:30   Paper Trail, parte 1", L"01/12/2026 20:00   Georgetown"};
        question.focus = 1;
        question.yes = L"Carregar";
        question.no = L"Voltar";
    } else if (kind == L"long") {
        question.title = L"Second Son";
        question.text = L"An error occurred while reading the game's data. Check that the disc or the downloaded "
                        L"data is not damaged, then start the game again. If the problem continues, delete the "
                        L"application and install it again.";
        question.yes = L"OK";
    } else {
        question.title = L"Second Son - Salvar";
        question.text = L"Salvar por cima deste save?";
        question.yes = L"Sim";
        question.no = L"Não";
    }
    bool saved = false;
    std::thread watcher([&] {
        HWND window = nullptr;
        for (int tries = 0; tries < 100 && window == nullptr; ++tries) {
            Sleep(50);
            window = FindWindowW(L"SecondSonNativeQuestion", nullptr);
        }
        if (window != nullptr) {
            Sleep(400); // drawn
            saved = SavePicture(window, argv[2]);
            PostMessageW(window, WM_CLOSE, 0, 0);
        }
    });
    const Host::ChoiceDialog::Answer answer = Host::ChoiceDialog::Ask(question);
    watcher.join();
    std::printf("picture %s; answer yes=%d item=%zu\n", saved ? "saved" : "NOT saved", answer.yes ? 1 : 0, answer.item);
    return saved ? 0 : 1;
}
