// SPDX-License-Identifier: GPL-3.0-or-later
// save-capture: while the legacy build (shadPS4.exe) runs and is in front, F7 saves a picture of
// the screen and a copy of the game's saves into this project's test saves
// (local\test-saves\NN-f7-<date>_<time>), so that the owner can collect saves of any place of the
// game for the port's checks. A short high double beep says it worked, a low one that it did not.
//
//   save-capture.exe [--launch=<shortcut or program>] [--saves_to=<folder>] [--capture_now]
//
// --launch opens the game first (the desktop shortcut, so that it follows wherever the build is).
// It waits for shadPS4.exe, and ends a few seconds after the game ends. The game's saves are
// found next to the running shadPS4.exe: user\home\<user>\savedata\CUSA00004. --capture_now (for
// testing this tool) saves once, from the game's window whatever is in front, and ends.
#include <windows.h>

#include <d3d11.h>
#include <dxgi1_2.h>
#include <shellapi.h>
#include <tlhelp32.h>
#include <mmsystem.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <cwctype>
#include <filesystem>
#include <string>
#include <vector>

#include "base/png.h"

namespace fs = std::filesystem;

namespace {

constexpr wchar_t kGame[] = L"shadPS4.exe";
constexpr wchar_t kTitle[] = L"CUSA00004";

fs::path g_saves_to;

template <typename T>
void Release(T*& p) {
    if (p != nullptr) {
        p->Release();
        p = nullptr;
    }
}

void Note(const std::wstring& text) {
    std::error_code ignored;
    fs::create_directories(g_saves_to, ignored);
    FILE* file = _wfopen((g_saves_to / L"save-capture.log").c_str(), L"ab");
    if (file == nullptr) {
        return;
    }
    SYSTEMTIME t;
    GetLocalTime(&t);
    char stamp[64];
    std::snprintf(stamp, sizeof(stamp), "%04u-%02u-%02u %02u:%02u:%02u  ", t.wYear, t.wMonth, t.wDay, t.wHour,
                  t.wMinute, t.wSecond);
    std::fputs(stamp, file);
    const int bytes = WideCharToMultiByte(CP_UTF8, 0, text.c_str(), -1, nullptr, 0, nullptr, nullptr);
    std::string utf8(bytes > 0 ? bytes - 1 : 0, '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.c_str(), -1, utf8.data(), bytes, nullptr, nullptr);
    std::fputs(utf8.c_str(), file);
    std::fputs("\r\n", file);
    std::fclose(file);
}

// The sound of a save: sounds\f7-salvo.mp3 next to this program, played through the normal Windows
// sound path (the same speakers and volume as the game). Without the file, the Windows "asterisk"
// sound; a failure plays the Windows error sound. (Beep() played nothing on the owner's PC.)
void BeepDone(bool ok) {
    if (ok) {
        wchar_t self[MAX_PATH] = {};
        GetModuleFileNameW(nullptr, self, MAX_PATH);
        const fs::path sound = fs::path(self).parent_path() / L"sounds" / L"f7-salvo.mp3";
        std::error_code ignored;
        if (fs::exists(sound, ignored)) {
            const std::wstring open = L"open \"" + sound.wstring() + L"\" type mpegvideo alias f7sound";
            if (mciSendStringW(open.c_str(), nullptr, 0, nullptr) == 0) {
                const bool played = mciSendStringW(L"play f7sound wait", nullptr, 0, nullptr) == 0;
                mciSendStringW(L"close f7sound", nullptr, 0, nullptr);
                if (played) {
                    return;
                }
            }
        }
        PlaySoundW(L"SystemAsterisk", nullptr, SND_ALIAS | SND_SYNC);
    } else {
        PlaySoundW(L"SystemHand", nullptr, SND_ALIAS | SND_SYNC);
    }
}

// The running game: its process id and its program's path; 0 if it is not running.
DWORD FindGame(fs::path* program) {
    const HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot == INVALID_HANDLE_VALUE) {
        return 0;
    }
    PROCESSENTRY32W entry{sizeof(entry)};
    DWORD found = 0;
    for (BOOL more = Process32FirstW(snapshot, &entry); more; more = Process32NextW(snapshot, &entry)) {
        if (_wcsicmp(entry.szExeFile, kGame) == 0) {
            found = entry.th32ProcessID;
            break;
        }
    }
    CloseHandle(snapshot);
    if (found != 0 && program != nullptr) {
        const HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, found);
        if (process != nullptr) {
            wchar_t path[MAX_PATH * 2];
            DWORD size = static_cast<DWORD>(std::size(path));
            if (QueryFullProcessImageNameW(process, 0, path, &size)) {
                *program = path;
            }
            CloseHandle(process);
        }
    }
    return found;
}

// The game's main window: its first visible top-level window.
HWND GameWindow(DWORD game) {
    struct Search {
        DWORD game;
        HWND found;
    } search{game, nullptr};
    EnumWindows(
        [](HWND window, LPARAM data) -> BOOL {
            auto* s = reinterpret_cast<Search*>(data);
            DWORD owner = 0;
            GetWindowThreadProcessId(window, &owner);
            if (owner == s->game && IsWindowVisible(window) && GetWindow(window, GW_OWNER) == nullptr) {
                s->found = window;
                return FALSE;
            }
            return TRUE;
        },
        reinterpret_cast<LPARAM>(&search));
    return search.found;
}

// The game's window in front: the one that has the keyboard, if it belongs to the game.
HWND GameWindowInFront(DWORD game) {
    const HWND window = GetForegroundWindow();
    DWORD owner = 0;
    GetWindowThreadProcessId(window, &owner);
    return owner == game ? window : nullptr;
}

// The picture on the screen inside the window's client area, as 0xAARRGGBB rows (what the
// monitor shows, through the desktop duplication of the monitor the window is on).
bool CaptureWindow(HWND window, std::vector<u32>* pixels, u32* width, u32* height, std::wstring* why) {
    RECT client{};
    GetClientRect(window, &client);
    POINT corner{0, 0};
    ClientToScreen(window, &corner);
    const HMONITOR monitor = MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST);

    IDXGIFactory1* factory = nullptr;
    IDXGIAdapter1* adapter = nullptr;
    IDXGIOutput* output = nullptr;
    IDXGIOutput1* output1 = nullptr;
    ID3D11Device* device = nullptr;
    ID3D11DeviceContext* context = nullptr;
    IDXGIOutputDuplication* duplication = nullptr;
    IDXGIResource* resource = nullptr;
    ID3D11Texture2D* frame = nullptr;
    ID3D11Texture2D* staging = nullptr;
    bool ok = false;
    DXGI_OUTPUT_DESC output_desc{};
    if (FAILED(CreateDXGIFactory1(__uuidof(IDXGIFactory1), reinterpret_cast<void**>(&factory)))) {
        *why = L"no DXGI factory";
        return false;
    }
    for (UINT a = 0; output == nullptr && factory->EnumAdapters1(a, &adapter) != DXGI_ERROR_NOT_FOUND; ++a) {
        for (UINT o = 0; adapter->EnumOutputs(o, &output) != DXGI_ERROR_NOT_FOUND; ++o) {
            output->GetDesc(&output_desc);
            if (output_desc.Monitor == monitor) {
                break;
            }
            Release(output);
        }
        if (output == nullptr) {
            Release(adapter);
        }
    }
    bool frame_held = false;
    do {
        if (output == nullptr) {
            *why = L"the game's monitor was not found";
            break;
        }
        if (FAILED(D3D11CreateDevice(adapter, D3D_DRIVER_TYPE_UNKNOWN, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION,
                                     &device, nullptr, &context)) ||
            FAILED(output->QueryInterface(__uuidof(IDXGIOutput1), reinterpret_cast<void**>(&output1))) ||
            FAILED(output1->DuplicateOutput(device, &duplication))) {
            *why = L"the screen could not be duplicated";
            break;
        }
        // A frame with a picture in it (the first ones after the duplication starts may be empty;
        // a game shows a new picture every few milliseconds).
        DXGI_OUTDUPL_FRAME_INFO info{};
        bool pictured = false;
        for (int tries = 0; tries < 20 && !pictured; ++tries) {
            if (FAILED(duplication->AcquireNextFrame(100, &info, &resource))) {
                continue;
            }
            if (info.LastPresentTime.QuadPart != 0) {
                pictured = true;
                break;
            }
            Release(resource);
            duplication->ReleaseFrame();
        }
        if (!pictured) {
            *why = L"no picture came from the screen";
            break;
        }
        frame_held = true;
        if (FAILED(resource->QueryInterface(__uuidof(ID3D11Texture2D), reinterpret_cast<void**>(&frame)))) {
            *why = L"the screen's picture is not a texture";
            break;
        }
        D3D11_TEXTURE2D_DESC desc{};
        frame->GetDesc(&desc);
        if (desc.Format != DXGI_FORMAT_B8G8R8A8_UNORM && desc.Format != DXGI_FORMAT_B8G8R8A8_UNORM_SRGB) {
            *why = L"the screen's picture has a format this tool does not read";
            break;
        }
        desc.Usage = D3D11_USAGE_STAGING;
        desc.BindFlags = 0;
        desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        desc.MiscFlags = 0;
        if (FAILED(device->CreateTexture2D(&desc, nullptr, &staging))) {
            *why = L"no room to read the picture";
            break;
        }
        context->CopyResource(staging, frame);
        D3D11_MAPPED_SUBRESOURCE mapped{};
        if (FAILED(context->Map(staging, 0, D3D11_MAP_READ, 0, &mapped))) {
            *why = L"the picture could not be read";
            break;
        }
        // The window's client area, in the monitor's picture (clipped to it).
        const RECT& screen = output_desc.DesktopCoordinates;
        const LONG left = std::max<LONG>(corner.x, screen.left) - screen.left;
        const LONG top = std::max<LONG>(corner.y, screen.top) - screen.top;
        const LONG right = std::min<LONG>(corner.x + client.right, screen.right) - screen.left;
        const LONG bottom = std::min<LONG>(corner.y + client.bottom, screen.bottom) - screen.top;
        const bool whole = right <= left || bottom <= top;
        const LONG x0 = whole ? 0 : left, y0 = whole ? 0 : top;
        const LONG x1 = whole ? static_cast<LONG>(desc.Width) : std::min<LONG>(right, desc.Width);
        const LONG y1 = whole ? static_cast<LONG>(desc.Height) : std::min<LONG>(bottom, desc.Height);
        *width = static_cast<u32>(x1 - x0);
        *height = static_cast<u32>(y1 - y0);
        pixels->resize(static_cast<size_t>(*width) * *height);
        for (LONG y = y0; y < y1; ++y) {
            const u32* row = reinterpret_cast<const u32*>(static_cast<const u8*>(mapped.pData) + y * mapped.RowPitch);
            std::memcpy(pixels->data() + static_cast<size_t>(y - y0) * *width, row + x0, 4ull * *width);
        }
        context->Unmap(staging, 0);
        ok = true;
    } while (false);
    if (frame_held) {
        duplication->ReleaseFrame();
    }
    Release(staging);
    Release(frame);
    Release(resource);
    Release(duplication);
    Release(context);
    Release(device);
    Release(output1);
    Release(output);
    Release(adapter);
    Release(factory);
    return ok;
}

// The same picture through the screen's own device context, when the duplication is not possible.
bool CaptureWindowGdi(HWND window, std::vector<u32>* pixels, u32* width, u32* height) {
    RECT client{};
    GetClientRect(window, &client);
    POINT corner{0, 0};
    ClientToScreen(window, &corner);
    *width = static_cast<u32>(client.right);
    *height = static_cast<u32>(client.bottom);
    if (*width == 0 || *height == 0) {
        return false;
    }
    const HDC screen = GetDC(nullptr);
    const HDC memory = CreateCompatibleDC(screen);
    BITMAPINFO info{};
    info.bmiHeader.biSize = sizeof(info.bmiHeader);
    info.bmiHeader.biWidth = static_cast<LONG>(*width);
    info.bmiHeader.biHeight = -static_cast<LONG>(*height); // rows from the top
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    info.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr;
    const HBITMAP bitmap = CreateDIBSection(screen, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
    bool ok = false;
    if (bitmap != nullptr) {
        const HGDIOBJ before = SelectObject(memory, bitmap);
        ok = BitBlt(memory, 0, 0, static_cast<int>(*width), static_cast<int>(*height), screen, corner.x, corner.y,
                    SRCCOPY | CAPTUREBLT) != FALSE;
        if (ok) {
            pixels->assign(static_cast<const u32*>(bits), static_cast<const u32*>(bits) + size_t{*width} * *height);
        }
        SelectObject(memory, before);
        DeleteObject(bitmap);
    }
    DeleteDC(memory);
    ReleaseDC(nullptr, screen);
    return ok;
}

// What the save folder holds now: names, sizes and times, to see whether the game was writing it
// while it was copied.
std::wstring Signature(const fs::path& folder) {
    std::wstring text;
    std::error_code error;
    for (fs::recursive_directory_iterator it(folder, error), end; !error && it != end; it.increment(error)) {
        if (it->is_regular_file(error)) {
            text += it->path().wstring() + L"|" + std::to_wstring(it->file_size(error)) + L"|" +
                    std::to_wstring(it->last_write_time(error).time_since_epoch().count()) + L"\n";
        }
    }
    return text;
}

// The game's save folder next to the running program: user\home\<user>\savedata\CUSA00004.
fs::path GameSaves(const fs::path& program) {
    const fs::path home = program.parent_path() / L"user" / L"home";
    std::error_code error;
    for (fs::directory_iterator it(home, error), end; !error && it != end; it.increment(error)) {
        const fs::path saves = it->path() / L"savedata" / kTitle;
        if (fs::is_directory(saves, error)) {
            return saves;
        }
    }
    return {};
}

// The next folder of the test saves: two digits after the highest there, then "-f7-" and the time.
fs::path NextFolder() {
    unsigned highest = 0;
    std::error_code error;
    for (fs::directory_iterator it(g_saves_to, error), end; !error && it != end; it.increment(error)) {
        const std::wstring name = it->path().filename().wstring();
        if (it->is_directory(error) && name.size() >= 3 && iswdigit(name[0]) && iswdigit(name[1]) && name[2] == L'-') {
            highest = std::max<unsigned>(highest, static_cast<unsigned>((name[0] - L'0') * 10 + (name[1] - L'0')));
        }
    }
    SYSTEMTIME t;
    GetLocalTime(&t);
    wchar_t name[96];
    swprintf(name, std::size(name), L"%02u-f7-%04u-%02u-%02u_%02uh%02um%02us", highest + 1, t.wYear, t.wMonth, t.wDay,
             t.wHour, t.wMinute, t.wSecond);
    return g_saves_to / name;
}

void WriteText(const fs::path& path, const std::wstring& text) {
    FILE* file = _wfopen(path.c_str(), L"wb");
    if (file == nullptr) {
        return;
    }
    const int bytes = WideCharToMultiByte(CP_UTF8, 0, text.c_str(), -1, nullptr, 0, nullptr, nullptr);
    std::string utf8(bytes > 0 ? bytes - 1 : 0, '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.c_str(), -1, utf8.data(), bytes, nullptr, nullptr);
    std::fwrite("\xEF\xBB\xBF", 1, 3, file); // so that Notepad reads it as UTF-8
    std::fwrite(utf8.data(), 1, utf8.size(), file);
    std::fclose(file);
}

// F7: the picture first (the moment the key was pressed), then the saves.
void Capture(DWORD game, const fs::path& program, HWND window) {
    std::vector<u32> pixels;
    u32 width = 0, height = 0;
    std::wstring why;
    bool pictured = CaptureWindow(window, &pixels, &width, &height, &why);
    if (pictured && std::all_of(pixels.begin(), pixels.end(), [](u32 p) { return (p & 0xFFFFFF) == 0; })) {
        pictured = false;
        why = L"the picture was all black";
    }
    if (!pictured) {
        Note(L"picture through the desktop duplication failed (" + why + L"); trying the screen's device context");
        pictured = CaptureWindowGdi(window, &pixels, &width, &height);
    }
    const fs::path saves = GameSaves(program);
    if (saves.empty()) {
        Note(L"the game's saves were not found next to " + program.wstring());
        BeepDone(false);
        return;
    }
    const fs::path folder = NextFolder();
    std::error_code error;
    fs::create_directories(folder, error);
    if (pictured) {
        for (u32& p : pixels) {
            p |= 0xFF000000u;
        }
        if (!Png::Write((folder / L"foto.png").wstring(), pixels.data(), width, height)) {
            pictured = false;
            Note(L"the picture could not be written");
        }
    }
    // The game may be writing a save right now: copy until two copies in a row see the same files.
    bool copied = false;
    for (int tries = 0; tries < 4 && !copied; ++tries) {
        const std::wstring before = Signature(saves);
        fs::remove_all(folder / kTitle, error);
        error.clear();
        fs::copy(saves, folder / kTitle, fs::copy_options::recursive | fs::copy_options::overwrite_existing, error);
        copied = !error && before == Signature(saves);
        if (!copied) {
            Sleep(1000);
        }
    }
    SYSTEMTIME t;
    GetLocalTime(&t);
    wchar_t when[64];
    swprintf(when, std::size(when), L"%02u/%02u/%04u às %02u:%02u:%02u", t.wDay, t.wMonth, t.wYear, t.wHour, t.wMinute,
             t.wSecond);
    std::wstring text = L"Guardado com a tecla F7 no build antigo em " + std::wstring(when) + L".\r\n\r\n";
    text += pictured ? L"foto.png: a tela no instante em que a tecla foi apertada.\r\n"
                     : L"foto.png: não saiu (veja save-capture.log).\r\n";
    text += L"CUSA00004: cópia dos saves do jogo nesse instante. O jogo volta no último ponto de salvamento\r\n"
            L"antes da foto, não no instante exato.\r\n\r\nVagas copiadas:\r\n";
    for (fs::directory_iterator it(folder / kTitle, error), end; !error && it != end; it.increment(error)) {
        text += L"  " + it->path().filename().wstring() + L"\r\n";
    }
    WriteText(folder / L"LEIA.txt", text);
    Note(std::wstring(copied ? L"saved " : L"saves NOT copied (the game kept writing them) ") + folder.wstring() +
         (pictured ? L" with the picture" : L" without the picture"));
    BeepDone(copied);
}

} // namespace

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2); // the screen in real pixels
    const HANDLE single = CreateMutexW(nullptr, TRUE, L"Local\\SecondSonNative.SaveCapture");
    if (single == nullptr || GetLastError() == ERROR_ALREADY_EXISTS) {
        return 0; // one is running already
    }
    wchar_t self[MAX_PATH * 2];
    GetModuleFileNameW(nullptr, self, static_cast<DWORD>(std::size(self)));
    // Built into <project>\build\<configuration>\: the test saves are in <project>\local\test-saves.
    g_saves_to = fs::path(self).parent_path().parent_path().parent_path() / L"local" / L"test-saves";
    std::wstring launch;
    bool capture_now = false;
    int count = 0;
    LPWSTR* args = CommandLineToArgvW(GetCommandLineW(), &count);
    for (int i = 1; args != nullptr && i < count; ++i) {
        const std::wstring arg = args[i];
        if (arg.rfind(L"--launch=", 0) == 0) {
            launch = arg.substr(9);
        } else if (arg.rfind(L"--saves_to=", 0) == 0) {
            g_saves_to = arg.substr(11);
        } else if (arg == L"--capture_now") {
            capture_now = true;
        }
    }
    LocalFree(args);
    if (!launch.empty() && FindGame(nullptr) == 0) {
        ShellExecuteW(nullptr, L"open", launch.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    }
    // The game: waited for (the launcher may take a while), then watched until it ends.
    fs::path program;
    DWORD game = 0;
    for (int seconds = 0; game == 0 && seconds < 15 * 60; ++seconds) {
        game = FindGame(&program);
        if (game == 0) {
            Sleep(1000);
        }
    }
    if (game == 0) {
        Note(L"the game did not start within 15 minutes");
        return 0;
    }
    if (capture_now) {
        for (int tries = 0; tries < 50 && GameWindow(game) == nullptr; ++tries) {
            Sleep(100);
        }
        Sleep(500); // its first picture on the screen
        if (const HWND window = GameWindow(game)) {
            Capture(game, program, window);
        } else {
            Note(L"--capture_now: the game has no window");
        }
        return 0;
    }
    if (!RegisterHotKey(nullptr, 1, MOD_NOREPEAT, VK_F7)) {
        Note(L"F7 is taken by another program; nothing will be saved");
        BeepDone(false);
        return 1;
    }
    Note(L"watching " + program.wstring() + L" (F7 saves to " + g_saves_to.wstring() + L")");
    for (;;) {
        HANDLE process = OpenProcess(SYNCHRONIZE, FALSE, game);
        bool running = process != nullptr;
        while (running) {
            const DWORD woke = MsgWaitForMultipleObjects(1, &process, FALSE, INFINITE, QS_ALLINPUT);
            if (woke == WAIT_OBJECT_0) {
                running = false;
                break;
            }
            MSG message;
            while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
                if (message.message == WM_HOTKEY && message.wParam == 1) {
                    if (const HWND window = GameWindowInFront(game)) {
                        Capture(game, program, window);
                    } else {
                        Note(L"F7 pressed while another window was in front: nothing saved");
                    }
                }
            }
        }
        if (process != nullptr) {
            CloseHandle(process);
        }
        // The game ended; it may come back (the launcher restarting it): give it a few seconds.
        game = 0;
        for (int tries = 0; game == 0 && tries < 10; ++tries) {
            Sleep(1000);
            game = FindGame(&program);
        }
        if (game == 0) {
            break;
        }
    }
    UnregisterHotKey(nullptr, 1);
    Note(L"the game ended");
    return 0;
}
