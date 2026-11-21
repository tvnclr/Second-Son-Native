// SPDX-License-Identifier: GPL-3.0-or-later
#include "host/gamepad.h"

#include <windows.h>

#include <Xinput.h>

#include <atomic>
#include <cmath>
#include <mutex>
#include <string>
#include <vector>

#include "base/log.h"
#include "core/runtime.h"
#include "host/dualsense.h"
#include "host/mouse_camera.h"
#include "host/window.h"

namespace Host::Gamepad {
namespace {

// The PS4 controller's button bits.
constexpr u32 kL3 = 0x2, kR3 = 0x4, kOptions = 0x8, kUp = 0x10, kRight = 0x20, kDown = 0x40, kLeft = 0x80;
constexpr u32 kL2 = 0x100, kR2 = 0x200, kL1 = 0x400, kR1 = 0x800, kTriangle = 0x1000, kCircle = 0x2000;
constexpr u32 kCross = 0x4000, kSquare = 0x8000, kTouchPad = 0x100000;
constexpr u8 kTriggerPressed = 30; // of 255: below it a trigger counts as released

using GetStateFunction = DWORD(WINAPI*)(DWORD, XINPUT_STATE*);

struct Devices {
    std::mutex lock;
    GetStateFunction get_state = nullptr;
    bool loaded = false;
    s32 slot = -1;           // the controller in use, -1 none
    ULONGLONG next_look = 0; // asking about empty slots is slow: not every read
};

Devices& GetDevices() {
    static Devices devices;
    return devices;
}

u8 StickAxis(SHORT value, bool flip) {
    s32 v = flip ? -(static_cast<s32>(value) + 1) : value; // -32768..32767, flipped for y (PS4: down is up)
    return static_cast<u8>((v + 32768) >> 8);
}

void ReadController(Devices& d, State* out) {
    if (!d.loaded) {
        d.loaded = true;
        HMODULE module = LoadLibraryW(L"xinput1_4.dll");
        if (module == nullptr) {
            module = LoadLibraryW(L"xinput9_1_0.dll");
        }
        if (module != nullptr) {
            d.get_state = reinterpret_cast<GetStateFunction>(GetProcAddress(module, "XInputGetState"));
        }
        LOG_INFO("host.gamepad", "Xbox-style controllers: %s; the keyboard works while the window has the focus",
                 d.get_state != nullptr ? "read through XInput" : "XInput is missing");
    }
    if (d.get_state == nullptr) {
        return;
    }
    XINPUT_STATE state{};
    if (d.slot >= 0 && d.get_state(static_cast<DWORD>(d.slot), &state) != ERROR_SUCCESS) {
        LOG_INFO("host.gamepad", "the controller in slot %d went away", d.slot);
        d.slot = -1;
    }
    if (d.slot < 0) {
        const ULONGLONG now = GetTickCount64();
        if (now < d.next_look) {
            return;
        }
        d.next_look = now + 2000;
        for (DWORD n = 0; n < XUSER_MAX_COUNT; ++n) {
            if (d.get_state(n, &state) == ERROR_SUCCESS) {
                d.slot = static_cast<s32>(n);
                LOG_INFO("host.gamepad", "a controller in slot %lu is used as the PS4 controller", n);
                break;
            }
        }
        if (d.slot < 0) {
            return;
        }
    }
    const XINPUT_GAMEPAD& g = state.Gamepad;
    const struct {
        WORD xbox;
        u32 ps4;
    } kButtons[] = {{XINPUT_GAMEPAD_A, kCross},          {XINPUT_GAMEPAD_B, kCircle},
                    {XINPUT_GAMEPAD_X, kSquare},         {XINPUT_GAMEPAD_Y, kTriangle},
                    {XINPUT_GAMEPAD_LEFT_SHOULDER, kL1}, {XINPUT_GAMEPAD_RIGHT_SHOULDER, kR1},
                    {XINPUT_GAMEPAD_LEFT_THUMB, kL3},    {XINPUT_GAMEPAD_RIGHT_THUMB, kR3},
                    {XINPUT_GAMEPAD_START, kOptions},    {XINPUT_GAMEPAD_BACK, kTouchPad},
                    {XINPUT_GAMEPAD_DPAD_UP, kUp},       {XINPUT_GAMEPAD_DPAD_RIGHT, kRight},
                    {XINPUT_GAMEPAD_DPAD_DOWN, kDown},   {XINPUT_GAMEPAD_DPAD_LEFT, kLeft}};
    if ((g.wButtons & XINPUT_GAMEPAD_BACK) != 0 && out->touch == kNoTouch) {
        out->touch = kTouchMiddle; // the touch pad's click comes with a finger on it
    }
    for (const auto& b : kButtons) {
        if ((g.wButtons & b.xbox) != 0) {
            out->buttons |= b.ps4;
        }
    }
    out->left_x = StickAxis(g.sThumbLX, false);
    out->left_y = StickAxis(g.sThumbLY, true);
    out->right_x = StickAxis(g.sThumbRX, false);
    out->right_y = StickAxis(g.sThumbRY, true);
    out->l2 = g.bLeftTrigger;
    out->r2 = g.bRightTrigger;
}

bool Down(int key) {
    return (GetAsyncKeyState(key) & 0x8000) != 0;
}

void ReadKeyboard(State* out) {
    if (!Window::Focused()) {
        return;
    }
    const struct {
        int key;
        u32 ps4;
    } kKeys[] = {{VK_SPACE, kCross},       {VK_LSHIFT, kCircle},   {'C', kSquare},         {'F', kTriangle},
                 {'Q', kL1},               {'E', kR1},             {'U', kL3},             {'O', kR3},
                 {VK_RETURN, kOptions},    {VK_ESCAPE, kOptions},  {VK_UP, kUp},           {VK_RIGHT, kRight},
                 {VK_DOWN, kDown},         {VK_LEFT, kLeft},       {VK_NUMPAD8, kTriangle}, {VK_NUMPAD6, kCircle},
                 {VK_NUMPAD2, kCross},     {VK_NUMPAD4, kSquare}};
    for (const auto& k : kKeys) {
        if (Down(k.key)) {
            out->buttons |= k.ps4;
        }
    }
    // The touch pad: the game wants a finger on it (where it presses), not only the click (in the
    // water, "return to shore" is a press of the pad).
    const u8 touch = Down('R') ? kTouchLeft : Down('G') ? kTouchRight : Down(VK_TAB) ? kTouchMiddle : kNoTouch;
    if (touch != kNoTouch) {
        out->buttons |= kTouchPad;
        out->touch = touch;
    }
    const auto axis = [](bool low, bool high, u8 now) -> u8 {
        return low && !high ? 0x00 : high && !low ? 0xFF : now;
    };
    // W A S D as on a PC keyboard: one key is that direction at full speed, two keys together are
    // the 45-degree direction between them at the same speed (a point on the stick's circle, not
    // its square corner, which reads as a longer push at another angle).
    const s32 keys_x = (Down('D') ? 1 : 0) - (Down('A') ? 1 : 0);
    const s32 keys_y = (Down('S') ? 1 : 0) - (Down('W') ? 1 : 0);
    if (keys_x != 0 || keys_y != 0) {
        const float reach = keys_x != 0 && keys_y != 0 ? 128.0f * 0.70710678f : 128.0f;
        const auto place = [reach](s32 sign) -> u8 {
            const s32 value = 0x80 + static_cast<s32>(std::lround(static_cast<float>(sign) * reach));
            return static_cast<u8>(value < 0 ? 0 : value > 0xFF ? 0xFF : value);
        };
        out->left_x = place(keys_x);
        out->left_y = place(keys_y);
    }
    out->right_x = axis(Down('J'), Down('L'), out->right_x);
    out->right_y = axis(Down('I'), Down('K'), out->right_y);
}

// The mouse held by the window: while playing, its movement since the last read turns the game's
// camera directly (MouseCamera); in menus and scenes it tilts the right stick (the game turns at a
// speed set by the tilt). Its left button is R2 (fire), its right one L2 (aim).
void ReadMouse(State* out) {
    s32 dx = 0, dy = 0;
    u32 buttons = 0;
    Window::TakeMouse(&dx, &dy, &buttons);
    // - and = make the mouse slower or faster while playing (a quarter a press), as in the legacy
    // build: the camera's speed, or the stick's sensitivity when the mouse tilts the stick; the
    // value to keep goes in the log (mouse_camera_speed or mouse_sensitivity in ssn.cfg).
    static float sensitivity = Config::Get().mouse_sensitivity;
    static bool slower_held = false, faster_held = false;
    const bool slower = Window::Focused() && Down(VK_OEM_MINUS), faster = Window::Focused() && Down(VK_OEM_PLUS);
    if ((slower && !slower_held) || (faster && !faster_held)) {
        if (MouseCamera::Active()) { // the mouse turns the camera itself: its speed
            const float speed = MouseCamera::ScaleSpeed(slower ? 1.0f / 1.25f : 1.25f);
            LOG_INFO("host.gamepad", "mouse camera speed %.2f degrees per 100 counts (mouse_camera_speed = %.2f in "
                                     "ssn.cfg keeps it)", speed, speed);
        } else {
            sensitivity = slower ? sensitivity / 1.25f : sensitivity * 1.25f;
            sensitivity = sensitivity < 1.0f ? 1.0f : sensitivity > 256.0f ? 256.0f : sensitivity;
            LOG_INFO("host.gamepad", "mouse sensitivity %.1f (mouse_sensitivity = %.1f in ssn.cfg keeps it)",
                     sensitivity, sensitivity);
        }
    }
    slower_held = slower;
    faster_held = faster;
    if (MouseCamera::Active()) { // gameplay: the motion goes to the camera's angles, not the stick
        MouseCamera::AddMotion(dx, dy);
        dx = dy = 0;
    }
    const auto tilt = [](s32 counts, u8 now) -> u8 {
        if (counts == 0) {
            return now;
        }
        const s32 value = 0x80 + static_cast<s32>(static_cast<float>(counts) * sensitivity);
        return static_cast<u8>(value < 0 ? 0 : value > 0xFF ? 0xFF : value);
    };
    out->right_x = tilt(dx, out->right_x);
    out->right_y = tilt(dy, out->right_y);
    if ((buttons & 1) != 0) {
        out->r2 = 0xFF;
    }
    if ((buttons & 2) != 0) {
        out->l2 = 0xFF;
    }
}

} // namespace

// pad_script: the presses it lists, read from the setting once.
struct Press {
    u64 from_ms, to_ms;
    u32 button;
    bool l2, r2;
};
const std::vector<Press>& ScriptedPresses() {
    static const std::vector<Press> presses = [] {
        struct Name {
            const wchar_t* name;
            u32 button;
        };
        static constexpr Name kNames[] = {
            {L"cross", kCross}, {L"circle", kCircle}, {L"square", kSquare},     {L"triangle", kTriangle},
            {L"options", kOptions}, {L"touchpad", kTouchPad}, {L"up", kUp},  {L"down", kDown},
            {L"left", kLeft},   {L"right", kRight},   {L"l1", kL1},             {L"r1", kR1},
            {L"l2", kL2},       {L"r2", kR2},         {L"l3", kL3},             {L"r3", kR3}};
        std::vector<Press> list;
        const std::wstring& script = Config::Get().pad_script;
        size_t at = 0;
        while (at < script.size()) {
            size_t end = script.find(L',', at);
            if (end == std::wstring::npos) {
                end = script.size();
            }
            const std::wstring entry = script.substr(at, end - at);
            at = end + 1;
            const size_t colon = entry.find(L':');
            if (colon == std::wstring::npos) {
                LOG_WARN("host.gamepad", "pad_script: '%ls' has no button", entry.c_str());
                continue;
            }
            const size_t second_colon = entry.find(L':', colon + 1);
            const std::wstring button = entry.substr(colon + 1, second_colon == std::wstring::npos
                                                                     ? std::wstring::npos
                                                                     : second_colon - colon - 1);
            const double second = _wtof(entry.substr(0, colon).c_str());
            const u64 ms = second_colon == std::wstring::npos ? 250 : _wtoi(entry.substr(second_colon + 1).c_str());
            const Name* found = nullptr;
            for (const Name& n : kNames) {
                found = found == nullptr && button == n.name ? &n : found;
            }
            if (found == nullptr) {
                LOG_WARN("host.gamepad", "pad_script: unknown button '%ls'", button.c_str());
                continue;
            }
            const u64 from = static_cast<u64>(second * 1000.0);
            list.push_back(Press{from, from + ms, found->button, found->button == kL2, found->button == kR2});
        }
        if (!list.empty()) {
            LOG_INFO("host.gamepad", "pad_script: %zu presses", list.size());
        }
        return list;
    }();
    return presses;
}

// 0: the game has the controller; 1: a question of the port's has it; 2: the question ended and
// the game gets it back once nothing is pressed.
std::atomic<int> g_held_by_system{0};

void HeldBySystem(bool held) {
    g_held_by_system.store(held ? 1 : 2);
}

bool AtRestForGame(const State& now) {
    int held = g_held_by_system.load();
    if (held == 2 && now.buttons == 0 && now.l2 < kTriggerPressed && now.r2 < kTriggerPressed) {
        g_held_by_system.compare_exchange_strong(held, 0);
        return false;
    }
    return held != 0;
}

void Read(State* out) {
    *out = State{};
    Devices& d = GetDevices();
    std::lock_guard guard(d.lock);
    DualSense::Reading pad;
    if (DualSense::Read(&pad)) { // a DualSense first; an Xbox-style controller adds its buttons
        out->buttons = pad.buttons;
        out->left_x = pad.left_x;
        out->left_y = pad.left_y;
        out->right_x = pad.right_x;
        out->right_y = pad.right_y;
        out->l2 = pad.l2;
        out->r2 = pad.r2;
        const u32 buttons = out->buttons;
        ReadController(d, out);
        out->buttons |= buttons;
    } else {
        ReadController(d, out);
    }
    ReadKeyboard(out);
    ReadMouse(out);
    const u32 walk = Config::Get().pad_walk; // test runs without hands: walk and look around
    if (walk != 0 && Log::Milliseconds() >= 1000ull * walk) {
        out->left_y = 0x00;
        out->right_x = 0xB0;
    }
    const u32 turn = Config::Get().pad_turn; // test runs without hands: turn the camera once
    if (turn != 0) {
        const u64 ms = Log::Milliseconds();
        const u32 again = Config::Get().pad_turn_every; // ... or again every this many seconds after it
        const u64 since = ms - 1000ull * turn;
        if (ms >= 1000ull * turn &&
            (again != 0 ? since % (1000ull * again) : since) < Config::Get().pad_turn_ms) {
            out->right_x = 0xFF;
        }
    }
    const u32 tilt = Config::Get().pad_tilt; // test runs: tilt the camera once (to look at the water, say)
    if (tilt != 0) {
        const u64 ms = Log::Milliseconds();
        if (ms >= 1000ull * tilt && ms - 1000ull * tilt < Config::Get().pad_tilt_ms) {
            out->right_y = Config::Get().pad_tilt_down ? 0xFF : 0x00;
        }
    }
    const u32 every = Config::Get().pad_cross_every; // test runs without hands
    if (every != 0) {
        const u64 ms = Log::Milliseconds();
        if (ms >= 1000ull * every && ms % (1000ull * every) < 250) {
            out->buttons |= kCross;
        }
    }
    const u32 attack = Config::Get().pad_attack_every; // test runs without hands: the powers, in turn
    if (attack != 0) {
        const u64 ms = Log::Milliseconds();
        if (ms >= 1000ull * attack && ms % (1000ull * attack) < 400) {
            switch (ms / (1000ull * attack) % 7) {
            case 0: out->r2 = 0xFF; break;
            case 1: out->buttons |= kSquare; break;
            case 2: out->buttons |= kCircle; break;
            case 3: out->buttons |= kTriangle; break;
            case 4: out->buttons |= kR1; break;
            case 5:
                out->l2 = 0xFF;
                out->r2 = 0xFF;
                break;
            default: out->buttons |= kDown; break;
            }
        }
    }
    if (!Config::Get().pad_script.empty()) { // test runs without hands: buttons at given moments
        const u64 ms = Log::Milliseconds();
        for (const Press& press : ScriptedPresses()) {
            if (ms >= press.from_ms && ms < press.to_ms) {
                out->buttons |= press.button;
                out->l2 = press.l2 ? 0xFF : out->l2;
                out->r2 = press.r2 ? 0xFF : out->r2;
            }
        }
    }
    const u32 hold = Config::Get().pad_r2_every; // test runs without hands: a charged shot, held
    if (hold != 0) {
        const u64 ms = Log::Milliseconds();
        if (ms >= 1000ull * hold && ms % (1000ull * hold) < Config::Get().pad_r2_ms) {
            out->r2 = 0xFF;
        }
    }
    if (out->l2 >= kTriggerPressed) {
        out->buttons |= kL2;
    }
    if (out->r2 >= kTriggerPressed) {
        out->buttons |= kR2;
    }
}

} // namespace Host::Gamepad
