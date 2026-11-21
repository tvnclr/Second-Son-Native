// SPDX-License-Identifier: GPL-3.0-or-later
#include "host/gamepad.h"

#include <windows.h>

#include <Xinput.h>

#include <atomic>
#include <algorithm>
#include <cmath>
#include <cstring>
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

// The hands used last (Read): true the keyboard and mouse, false a controller (KeyboardMouseLast).
std::atomic<bool> g_keyboard_mouse_last{false};

using GetStateFunction = DWORD(WINAPI*)(DWORD, XINPUT_STATE*);
using SetStateFunction = DWORD(WINAPI*)(DWORD, XINPUT_VIBRATION*);

struct Devices {
    std::mutex lock;
    GetStateFunction get_state = nullptr;
    SetStateFunction set_state = nullptr;
    u8 large = 0, small = 0; // what the Xbox-style controller's motors were last told
    bool loaded = false;
    s32 slot = -1;           // the controller in use, -1 none
    ULONGLONG next_look = 0; // asking about empty slots is slow: not every read
};

Devices& GetDevices() {
    static Devices devices;
    return devices;
}

// An Xbox-style stick as the PS4's two bytes. XInput sticks rest a little off centre, so their
// own dead zone (about a quarter of the way) is cut out, and what is past it is spread over the
// whole range starting just past the game's own small dead zone: without this the two dead zones
// added up and the camera turned slowly (owner, 21/11/2026).
void StickPair(SHORT x, SHORT y, SHORT dead_zone, u8* out_x, u8* out_y) {
    const float fx = static_cast<float>(x) / 32767.0f, fy = -static_cast<float>(y) / 32767.0f; // PS4: down is +
    const float m = std::sqrt(fx * fx + fy * fy);
    const float dz = static_cast<float>(dead_zone) / 32767.0f;
    float scale = 0.0f;
    if (m > dz) {
        constexpr float kGameDeadZone = 0.12f; // just past the 13 of 128 the controller information gives
        const float pushed = std::min(1.0f, (m - dz) / (0.95f - dz));
        scale = (kGameDeadZone + (1.0f - kGameDeadZone) * pushed) / m;
    }
    const auto byte = [](float v) {
        const float b = 128.0f + v * 127.5f;
        return static_cast<u8>(b < 0.0f ? 0.0f : b > 255.0f ? 255.0f : b);
    };
    *out_x = byte(std::clamp(fx * scale, -1.0f, 1.0f));
    *out_y = byte(std::clamp(fy * scale, -1.0f, 1.0f));
}

u8 StickAxis(SHORT value, bool flip) {
    s32 v = flip ? -(static_cast<s32>(value) + 1) : value; // -32768..32767, flipped for y (PS4: down is up)
    return static_cast<u8>((v + 32768) >> 8);
}

// Two fingers on the touch pad, one on each half (held together: the legacy build's way for the
// scenes that ask for both), pressing it.
void TwoFingers(State* out) {
    out->fingers = 2;
    out->finger[0] = State::Finger{480, 471, 1};
    out->finger[1] = State::Finger{1440, 471, 2};
    out->buttons |= kTouchPad;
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
            d.set_state = reinterpret_cast<SetStateFunction>(GetProcAddress(module, "XInputSetState"));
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
    // The touch pad, as in the legacy build (the owner liked it): d-pad up also puts a finger on
    // its left half and presses it (draining smoke, neon, ... at any time; it stays d-pad up too),
    // Back on its right half; both at once are two fingers (the car scene with Reggie wants both
    // halves held).
    const bool up = (g.wButtons & XINPUT_GAMEPAD_DPAD_UP) != 0, back = (g.wButtons & XINPUT_GAMEPAD_BACK) != 0;
    if (up || back) {
        out->buttons |= kTouchPad;
    }
    if (up && back) {
        TwoFingers(out);
    } else if (up && out->touch == kNoTouch) {
        out->touch = kTouchLeft;
    } else if (back && out->touch == kNoTouch) {
        out->touch = kTouchRight;
    }
    for (const auto& b : kButtons) {
        if ((g.wButtons & b.xbox) != 0) {
            out->buttons |= b.ps4;
        }
    }
    StickPair(g.sThumbLX, g.sThumbLY, XINPUT_GAMEPAD_LEFT_THUMB_DEADZONE, &out->left_x, &out->left_y);
    StickPair(g.sThumbRX, g.sThumbRY, XINPUT_GAMEPAD_RIGHT_THUMB_DEADZONE, &out->right_x, &out->right_y);
    out->l2 = g.bLeftTrigger;
    out->r2 = g.bRightTrigger;
}

// Whether a controller is in use, for the hands used last (Read): a button, or a stick or trigger
// pushed past half way (a stick resting a little off centre does not count).
bool PadUsed(const State& s) {
    const auto pushed = [](u8 axis) { return axis < 0x40 || axis > 0xC0; };
    return (s.buttons & ~(kL2 | kR2)) != 0 || pushed(s.left_x) || pushed(s.left_y) || pushed(s.right_x) ||
           pushed(s.right_y) || s.l2 >= 0x80 || s.r2 >= 0x80;
}

bool Down(int key) {
    return (GetAsyncKeyState(key) & 0x8000) != 0;
}

// True when one of the keys it reads is down (the hands used last).
bool ReadKeyboard(State* out) {
    if (!Window::Focused()) {
        return false;
    }
    const struct {
        int key;
        u32 ps4;
    } kKeys[] = {{VK_SPACE, kCross},       {VK_LSHIFT, kCircle},   {'C', kSquare},         {'F', kTriangle},
                 {'Q', kL1},               {'E', kR1},             {'U', kL3},             {'O', kR3},
                 {VK_RETURN, kOptions},    {VK_ESCAPE, kOptions},  {VK_UP, kUp},           {VK_RIGHT, kRight},
                 {VK_DOWN, kDown},         {VK_LEFT, kLeft},       {VK_NUMPAD8, kTriangle}, {VK_NUMPAD6, kCircle},
                 {VK_NUMPAD2, kCross},     {VK_NUMPAD4, kSquare},  {'M', kOptions}};
    bool any = false;
    for (const auto& k : kKeys) {
        if (Down(k.key)) {
            out->buttons |= k.ps4;
            any = true;
        }
    }
    // The touch pad: the game wants a finger on it (where it presses), not only the click (in the
    // water, "return to shore" is a press of the pad).
    if (Down('R') && Down('G')) {
        TwoFingers(out); // both halves at once
    }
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
    static constexpr int kMoreKeys[] = {'W', 'A', 'S', 'D', 'I', 'J', 'K', 'L', 'R', 'G', VK_TAB};
    for (const int key : kMoreKeys) {
        any = any || Down(key);
    }
    return any;
}

// The mouse held by the window: while playing, its movement since the last read turns the game's
// camera directly (MouseCamera); in menus and scenes it tilts the right stick (the game turns at a
// speed set by the tilt). Its left button is R2 (fire), its right one L2 (aim). Its wheel zooms the
// pause menu's map, held or not (below). True while one of its buttons is down (the window holding it).
bool ReadMouse(State* out, bool aim_pose, s32* pose_dx, s32* pose_dy) {
    s32 dx = 0, dy = 0;
    u32 buttons = 0;
    Window::TakeMouse(&dx, &dy, &buttons);
    if (aim_pose) { // the mouse aims the pose (Z or X held), or moves the T finger: not the camera
        *pose_dx = dx;
        *pose_dy = dy;
        dx = dy = 0;
    }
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
    const bool camera = MouseCamera::Active();
    if (camera && !aim_pose) { // gameplay: the motion goes to the camera's angles, not the stick
        MouseCamera::AddMotion(dx, dy);
        dx = dy = 0;
    }
    // The wheel: the pause menu's map zooms with the right stick's vertical axis, so in menus and
    // scenes a notch tilts that axis all the way for kWheelNotchMs (forward = up = zoom in, back =
    // down = zoom out), as PC games zoom a map; more notches make it longer, and turning the other
    // way starts anew. While playing, or while the mouse aims the pose or moves the T finger, the
    // wheel does nothing. It is taken at every read, so nothing piles up while it is unused.
    constexpr ULONGLONG kWheelNotchMs = 120;
    constexpr ULONGLONG kWheelMostMs = 1000; // a free-spinning wheel does not zoom on for seconds
    static ULONGLONG wheel_until = 0;
    static u8 wheel_y = 0x80;
    const s32 wheel = Window::TakeWheel();
    const ULONGLONG now = GetTickCount64();
    if (camera || aim_pose) {
        wheel_until = 0;
    } else if (wheel != 0) {
        const u8 y = wheel > 0 ? 0x00 : 0xFF; // the PS4's sticks: up is 0
        const ULONGLONG from = y == wheel_y && wheel_until > now ? wheel_until : now;
        const ULONGLONG turned = static_cast<ULONGLONG>(wheel > 0 ? wheel : -wheel);
        wheel_until = std::min(from + turned * kWheelNotchMs / WHEEL_DELTA, now + kWheelMostMs);
        wheel_y = y;
    }
    const bool wheel_zoom = now < wheel_until;
    // In menus and scenes, moving the mouse up and down zoomed the map by accident: it no longer
    // tilts the stick's vertical axis there (sideways still does). With mouse_camera=0 the mouse
    // tilts the stick while playing too, so there it still looks up and down, except while the
    // wheel zooms.
    if (!camera && (wheel_zoom || Config::Get().mouse_camera)) {
        dy = 0;
    }
    const auto tilt = [](s32 counts, u8 now) -> u8 {
        if (counts == 0) {
            return now;
        }
        const s32 value = 0x80 + static_cast<s32>(static_cast<float>(counts) * sensitivity);
        return static_cast<u8>(value < 0 ? 0 : value > 0xFF ? 0xFF : value);
    };
    out->right_x = tilt(dx, out->right_x);
    out->right_y = wheel_zoom ? wheel_y : tilt(dy, out->right_y);
    if ((buttons & 1) != 0) {
        out->r2 = 0xFF;
    }
    if ((buttons & 2) != 0) {
        out->l2 = 0xFF;
    }
    return buttons != 0;
}

// ---- The motion sensor without one (an Xbox-style controller, the keyboard and mouse) ----
// The game aims its spray can by where the controller points and asks for it to be held
// sideways and shaken (facts from the legacy build's study of the game, 14/10/2026: about 0.35
// radians of turn and 0.25 of tilt cover the whole cursor; sideways is the controller rolled a
// quarter turn; a shake is an acceleration over 2.5 g while rolled more than 30 degrees). Without
// a sensor, buttons and keys make a pose (the owner's layout, 21/11/2026):
//   - Xbox-style controller: L3 and R3 pressed together turn a sensor mode on and off. In it, A
//     held = the controller sideways, X held = shaking it, the right stick aims, and the left stick
//     is a finger on the touch pad where it is pushed. A, X and both sticks are kept from the game.
//   - Keyboard (the window having the focus), with no mode: Z held = sideways, X held = shaking,
//     and the mouse aims while either is held (once both are let go it turns the camera again).
//     Z and X are not PS4 buttons, so the game loses nothing: Space and C stay cross and square.
//     Elsewhere, T held is a finger on the touch pad that the mouse moves, and M is Options.
// Sideways turns the controller a quarter turn in 0.4 s; shaking alone tips it 45 degrees (enough
// for the game's shake test, short of sideways); both at once shake it while sideways.
struct Pose {
    float yaw = 0.0f, pitch = 0.0f, roll = 0.0f; // radians
    ULONGLONG shake_from = 0;
    bool shaking = false;
    bool pad_mode = false, both_clicks = false; // the Xbox-style controller's sensor mode
    bool pad_finger = false;                    // the left stick's finger is down
    u8 finger_id = 0;
    float last_q[4] = {0.0f, 0.0f, 0.0f, 1.0f};
    LARGE_INTEGER last{};
};

Pose& GetPose() {
    static Pose pose;
    return pose;
}

// A new touch number for a finger that comes down (the controller numbers its touches 0..127).
u8 NextFingerId() {
    Pose& p = GetPose();
    p.finger_id = static_cast<u8>((p.finger_id + 1) & 0x7F);
    return p.finger_id;
}

void QuatMul(const float a[4], const float b[4], float out[4]) {
    out[0] = a[3] * b[0] + a[0] * b[3] + a[1] * b[2] - a[2] * b[1];
    out[1] = a[3] * b[1] - a[0] * b[2] + a[1] * b[3] + a[2] * b[0];
    out[2] = a[3] * b[2] + a[0] * b[1] - a[1] * b[0] + a[2] * b[3];
    out[3] = a[3] * b[3] - a[0] * b[0] - a[1] * b[1] - a[2] * b[2];
}

// The pose for this read, into `out` (only while it is used: otherwise the controller rests flat).
// `key_sideways` / `key_shake`: the keyboard's Z / X held; `mouse_dx` / `mouse_dy`: the mouse's
// counts taken for aiming while one of them is held.
void MakePose(State* out, bool key_sideways, bool key_shake, s32 mouse_dx, s32 mouse_dy) {
    Pose& p = GetPose();
    constexpr float kPi = 3.14159265f;
    LARGE_INTEGER now, frequency;
    QueryPerformanceCounter(&now);
    QueryPerformanceFrequency(&frequency);
    float dt = p.last.QuadPart != 0 ? static_cast<float>(now.QuadPart - p.last.QuadPart) /
                                          static_cast<float>(frequency.QuadPart)
                                    : 0.0f;
    dt = dt > 0.1f ? 0.1f : dt;
    p.last = now;
    const ULONGLONG ms = GetTickCount64();
    // An Xbox-style controller's sensor mode: L3 and R3 pressed together turn it on and off.
    const bool both = (out->buttons & (kL3 | kR3)) == (kL3 | kR3);
    if (both && !p.both_clicks) {
        p.pad_mode = !p.pad_mode;
        LOG_INFO("host.gamepad", "controller sensor mode %s: A held = the controller sideways, X held = shaking it, "
                                 "the right stick aims, the left stick is a finger on the touch pad",
                 p.pad_mode ? "on" : "off");
    }
    p.both_clicks = both;
    bool sideways = false, shake = false;
    float aim_x = 0.0f, aim_y = 0.0f;
    const auto rate = [](u8 axis) {
        const float v = (static_cast<float>(axis) - 128.0f) / 127.0f;
        return std::fabs(v) < 0.15f ? 0.0f : v;
    };
    if (p.pad_mode) {
        sideways = (out->buttons & kCross) != 0;
        shake = (out->buttons & kSquare) != 0;
        out->buttons &= ~(kCross | kSquare);
        aim_x = rate(out->right_x);
        aim_y = rate(out->right_y);
        out->right_x = out->right_y = 0x80;
        // The left stick: a finger on the touch pad where it is pushed, down while it is pushed.
        const float fx = rate(out->left_x), fy = rate(out->left_y);
        if (fx != 0.0f || fy != 0.0f) {
            if (!p.pad_finger) {
                NextFingerId();
                p.pad_finger = true;
            }
            out->fingers = 1;
            out->finger[0].x = static_cast<u16>((fx + 1.0f) * 0.5f * 1919.0f);
            out->finger[0].y = static_cast<u16>((fy + 1.0f) * 0.5f * 942.0f);
            out->finger[0].id = p.finger_id;
        } else {
            p.pad_finger = false;
        }
        out->left_x = out->left_y = 0x80;
    }
    // The keyboard's Z and X are not PS4 buttons: there is nothing to take from the game.
    sideways = sideways || key_sideways;
    shake = shake || key_shake;
    if (shake && !p.shaking) {
        p.shake_from = ms;
    }
    p.shaking = shake;
    if (!sideways && !shake && p.roll < 0.01f && !p.pad_mode) {
        p.yaw = p.pitch = p.roll = 0.0f; // back at rest: the next pose starts flat and straight
        p.last_q[0] = p.last_q[1] = p.last_q[2] = 0.0f;
        p.last_q[3] = 1.0f;
        return;
    }
    constexpr float kRadiansPerCount = 2.5f * kPi / 180.0f / 100.0f; // the mouse: 2.5 degrees per 100 counts
    constexpr float kRadiansPerSecond = 35.0f * kPi / 180.0f;        // the stick, pushed all the way
    p.yaw -= kRadiansPerCount * static_cast<float>(mouse_dx) + kRadiansPerSecond * aim_x * dt;
    p.pitch -= kRadiansPerCount * static_cast<float>(mouse_dy) + kRadiansPerSecond * aim_y * dt;
    p.pitch = p.pitch < -1.4f ? -1.4f : p.pitch > 1.4f ? 1.4f : p.pitch;
    if (p.yaw > kPi) {
        p.yaw -= 2.0f * kPi;
    } else if (p.yaw < -kPi) {
        p.yaw += 2.0f * kPi;
    }
    const float target = sideways ? kPi * 0.5f : shake ? kPi * 0.25f : 0.0f;
    if (sideways && p.roll < target) {
        p.roll = std::min(target, p.roll + dt * (kPi * 0.5f) / 0.4f);
    } else {
        p.roll += (target - p.roll) * (1.0f - std::exp(-dt / 0.08f));
    }
    // Turned by yaw about y, then tilted by pitch about x, then rolled about z.
    const float qy[4] = {0.0f, std::sin(p.yaw * 0.5f), 0.0f, std::cos(p.yaw * 0.5f)};
    const float qx[4] = {std::sin(p.pitch * 0.5f), 0.0f, 0.0f, std::cos(p.pitch * 0.5f)};
    const float qz[4] = {0.0f, 0.0f, std::sin(p.roll * 0.5f), std::cos(p.roll * 0.5f)};
    float yp[4], q[4];
    QuatMul(qy, qx, yp);
    QuatMul(yp, qz, q);
    // What the accelerometer would feel: gravity's reaction, seen from the controller; a shake
    // swings it 2.5 g either way, 5 times a second.
    float g = 9.81f;
    if (shake) {
        g *= 1.0f + 2.5f * std::sin(2.0f * kPi * 5.0f * static_cast<float>(ms - p.shake_from) / 1000.0f);
    }
    out->acceleration[0] = g * 2.0f * (q[0] * q[1] + q[3] * q[2]);
    out->acceleration[1] = g * (1.0f - 2.0f * (q[0] * q[0] + q[2] * q[2]));
    out->acceleration[2] = g * 2.0f * (q[1] * q[2] - q[3] * q[0]);
    // The turning speed, from the change since the last read.
    if (dt > 0.0f) {
        const float back[4] = {-p.last_q[0], -p.last_q[1], -p.last_q[2], p.last_q[3]};
        float dq[4];
        QuatMul(back, q, dq);
        const float sign = dq[3] < 0.0f ? -1.0f : 1.0f;
        for (u32 i = 0; i < 3; ++i) {
            out->angular_velocity[i] = 2.0f * sign * dq[i] / dt;
        }
    }
    std::memcpy(out->orientation, q, sizeof(q));
    std::memcpy(p.last_q, q, sizeof(q));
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

bool KeyboardMouseLast() {
    return g_keyboard_mouse_last.load(std::memory_order_relaxed);
}

// The game's two motors (0..0xFF): to a Sony controller, and to the Xbox-style controller in use
// (XInput: the left motor is the strong low one, the right the light high one, 0..65535).
void Rumble(u8 large, u8 small) {
    DualSense::Rumble(large, small);
    Devices& d = GetDevices();
    std::lock_guard guard(d.lock);
    if (d.set_state == nullptr || d.slot < 0 || (large == d.large && small == d.small)) {
        return;
    }
    d.large = large;
    d.small = small;
    // The DualShock 4's motors spin up at much lower values than an Xbox controller's: a square
    // root curve lifts the light ones (the game's light rumble felt weak and odd: owner, 21/11/2026).
    const auto strength = [](u8 v) { return static_cast<WORD>(v == 0 ? 0 : std::sqrt(v / 255.0f) * 65535.0f); };
    XINPUT_VIBRATION motors{strength(large), strength(small)};
    d.set_state(static_cast<DWORD>(d.slot), &motors);
}

void Read(State* out) {
    *out = State{};
    Devices& d = GetDevices();
    std::lock_guard guard(d.lock);
    DualSense::Reading pad;
    bool sensor = false;
    const bool sony = DualSense::Read(&pad);
    if (sony) { // a Sony controller first; an Xbox-style controller adds its buttons
        out->buttons = pad.buttons;
        if (pad.motion) {
            sensor = true;
            std::memcpy(out->orientation, pad.orientation, sizeof(pad.orientation));
            std::memcpy(out->acceleration, pad.acceleration, sizeof(pad.acceleration));
            std::memcpy(out->angular_velocity, pad.angular_velocity, sizeof(pad.angular_velocity));
        }
        out->fingers = pad.fingers;
        for (u32 i = 0; i < pad.fingers; ++i) {
            out->finger[i] = State::Finger{pad.finger[i].x, pad.finger[i].y, pad.finger[i].id};
        }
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
    const bool pad_used = PadUsed(*out);
    // At the first read: with no controller at all (no Sony controller read, no Xbox-style one in a
    // slot), the keys are what the player has, so their pictures show from the start.
    static bool first_read = true;
    if (first_read) {
        first_read = false;
        if (!sony && d.slot < 0) {
            g_keyboard_mouse_last.store(true, std::memory_order_relaxed);
        }
    }
    const bool keyboard_used = ReadKeyboard(out);
    // Z held: the controller sideways; X held: shaking it (only when no Sony controller has its own
    // sensor). The mouse aims the pose while either is held, and the camera once both are let go.
    const bool key_sideways = !sensor && Window::Focused() && Down('Z');
    const bool key_shake = !sensor && Window::Focused() && Down('X');
    // T held: a finger on the touch pad (no press), moved by the mouse; it starts in the middle.
    static float finger_x = 960.0f, finger_y = 471.0f;
    static bool finger_down = false;
    const bool finger = Window::Focused() && Down('T');
    s32 taken_dx = 0, taken_dy = 0;
    const bool clicked = ReadMouse(out, key_sideways || key_shake || finger, &taken_dx, &taken_dy);
    if (finger) {
        if (!finger_down) {
            finger_x = 960.0f;
            finger_y = 471.0f;
            NextFingerId();
        }
        finger_x = std::clamp(finger_x + 2.0f * static_cast<float>(taken_dx), 0.0f, 1919.0f);
        finger_y = std::clamp(finger_y + 2.0f * static_cast<float>(taken_dy), 0.0f, 942.0f);
        out->fingers = 1;
        out->finger[0].x = static_cast<u16>(finger_x);
        out->finger[0].y = static_cast<u16>(finger_y);
        out->finger[0].id = GetPose().finger_id;
        taken_dx = taken_dy = 0;
    }
    finger_down = finger;
    // The hands used last, from the real controls only (the test inputs below do not count): a press
    // that starts on one side switches to it, so something still held on the other does not fight
    // it. Moving the mouse does not count: a resting mouse would fight the controller.
    const bool keys_used =
        keyboard_used || clicked || finger || (Window::Focused() && (Down('Z') || Down('X')));
    static bool pad_before = false, keys_before = false;
    if (keys_used && !keys_before) {
        g_keyboard_mouse_last.store(true, std::memory_order_relaxed);
    } else if (pad_used && !pad_before) {
        g_keyboard_mouse_last.store(false, std::memory_order_relaxed);
    }
    pad_before = pad_used;
    keys_before = keys_used;
    if (!sensor) {
        MakePose(out, key_sideways, key_shake, taken_dx, taken_dy);
    }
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
