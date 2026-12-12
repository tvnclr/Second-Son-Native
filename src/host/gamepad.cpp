// SPDX-License-Identifier: GPL-3.0-or-later
#include "host/gamepad.h"

#include <deque>
#include <windows.h>

#include <Xinput.h>

#include <atomic>
#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

#include "base/log.h"
#include "core/debug_moment.h"
#include "core/runtime.h"
#include "host/dualsense.h"
#include "host/input_tape.h"
#include "host/mouse_camera.h"
#include "host/notice.h"
#include "host/window.h"

namespace Host::Gamepad {
namespace {

// The PS4 controller's button bits.
constexpr u32 kL3 = 0x2, kR3 = 0x4, kOptions = 0x8, kUp = 0x10, kRight = 0x20, kDown = 0x40, kLeft = 0x80;
constexpr u32 kL2 = 0x100, kR2 = 0x200, kL1 = 0x400, kR1 = 0x800, kTriangle = 0x1000, kCircle = 0x2000;
constexpr u32 kCross = 0x4000, kSquare = 0x8000, kTouchPad = 0x100000;
constexpr u8 kTriggerPressed = 30; // of 255: below it a trigger counts as released

// The hands used last (Read): true the keyboard and mouse, false a controller (KeyboardMouseLast).
std::atomic<u8> g_family{static_cast<u8>(Family::kSony)}; // IconFamily
// The id of the menu the game has in front (DebugMoment::ForegroundMenuId), 0: none; read by Read.
std::atomic<u64> g_menu_in_front{0};
// The speeds of the controls window (Speeds), in percent; g_speeds_read: taken from the file.
std::atomic<u32> g_speed[4] = {75, 50, 40, 35};
std::atomic<ULONGLONG> g_keys_moving{0}; // when the movement keys were last seen held (GetTickCount64)
std::once_flag g_speeds_read;
constexpr const char* kSpeedNames[4] = {"mouse", "mouse_aim", "spray_stick", "map_keys"};

std::wstring SpeedsPath() {
    return Config::Get().user_dir + L"\\speeds.ini";
}

void ReadSpeeds() {
    std::call_once(g_speeds_read, [] {
        std::FILE* file = _wfopen(SpeedsPath().c_str(), L"rb");
        if (file == nullptr) {
            return;
        }
        char line[128];
        while (std::fgets(line, sizeof(line), file) != nullptr) {
            for (u32 i = 0; i < 4; ++i) {
                const size_t length = std::strlen(kSpeedNames[i]);
                if (std::strncmp(line, kSpeedNames[i], length) == 0 && line[length] == '=') {
                    const u32 value = static_cast<u32>(std::atoi(line + length + 1));
                    g_speed[i].store(std::clamp(value, kSpeedLowest, kSpeedHighest), std::memory_order_relaxed);
                }
            }
        }
        std::fclose(file);
    });
}

float SpeedFactor(u32 which) {
    ReadSpeeds();
    return static_cast<float>(g_speed[which].load(std::memory_order_relaxed)) / 100.0f;
}
// When the game last drew its OPTIONS page (GetTickCount64; NoteOptionsPageDrawn).
std::atomic<ULONGLONG> g_options_page_drawn{0};
// When the renderer last drew a spray can's motion prompt (the sideways hand, the shake strip) and
// an R2 block (GetTickCount64; NoteSprayPrompt).
std::atomic<ULONGLONG> g_spray_motion_drawn{0}, g_spray_r2_drawn{0};

// Whether the spray can's painting is on the screen (owner, 28/11/2026: the mouse did not move the
// can in the prologue's painting, and nothing said that Z had to be held). A motion prompt starts
// it (those pictures show only there); an R2 block keeps it going but never starts it (the R2
// stencils may show elsewhere). It ends 3 s after the last of its pictures once the game's own
// camera runs again (play is back), or 30 s after it whatever the camera does (the pictures may
// hide while the can sprays). Read is called on several threads: all of it atomic.
bool SprayOn() {
    static std::atomic<bool> on{false};
    const ULONGLONG now = GetTickCount64();
    const ULONGLONG motion = g_spray_motion_drawn.load(std::memory_order_relaxed);
    const ULONGLONG r2 = g_spray_r2_drawn.load(std::memory_order_relaxed);
    if (motion != 0 && now - motion < 1500) {
        if (!on.exchange(true, std::memory_order_relaxed)) {
            LOG_INFO("host.gamepad", "the spray can's painting is on the screen: the mouse aims the can");
        }
        return true;
    }
    if (!on.load(std::memory_order_relaxed)) {
        return false;
    }
    const ULONGLONG quiet = now - std::max(motion, r2);
    if (quiet >= 30000 || (quiet >= 3000 && MouseCamera::Active())) {
        if (on.exchange(false, std::memory_order_relaxed)) {
            LOG_INFO("host.gamepad", "the spray can's painting is over (no picture of it for %llu ms)", quiet);
        }
        return false;
    }
    return true;
}

// A binding's name for the hints: the key ("Z"), or the mouse button ("Left button").
std::wstring HintName(const std::string& icon) {
    std::string name = icon.rfind("key_", 0) == 0     ? icon.substr(4)
                       : icon == "mouse_left"          ? "Left button"
                       : icon == "mouse_right"         ? "Right button"
                       : icon == "mouse_middle"        ? "Middle button"
                       : icon.rfind("mouse_", 0) == 0 ? "Mouse " + icon.substr(6)
                                                       : icon;
    return std::wstring(name.begin(), name.end());
}

using GetStateFunction = DWORD(WINAPI*)(DWORD, XINPUT_STATE*);
using SetStateFunction = DWORD(WINAPI*)(DWORD, XINPUT_VIBRATION*);

struct Devices {
    std::mutex lock;
    GetStateFunction get_state = nullptr;
    SetStateFunction set_state = nullptr;
    u8 large = 0, small = 0; // what the Xbox-style controller's motors were last told
    bool loaded = false;
    bool used = false;       // the Xbox-style controller was used in this read (ReadController)
    // The View touch pad gesture's state (ReadController); made new when the controller goes away, so
    // that one coming back does not carry a half-made hold (tenth review, N1).
    struct ViewGesture {
        ULONGLONG from = 0, press_until = 0, last = 0;
        bool moved = false, in_pair = false;
        u8 id = 0;
        float x = 960.0f, y = 471.0f;
    } view;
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

u8 NextFingerId(); // below, with the pose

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
    d.used = false;
    if (d.get_state == nullptr) {
        return;
    }
    XINPUT_STATE state{};
    if (d.slot >= 0 && d.get_state(static_cast<DWORD>(d.slot), &state) != ERROR_SUCCESS) {
        LOG_INFO("host.gamepad", "the controller in slot %d went away", d.slot);
        d.slot = -1;
        d.view = {};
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
    const auto beyond_half = [](SHORT v) { return v < -16384 || v > 16384; };
    d.used = g.wButtons != 0 || g.bLeftTrigger >= 0x80 || g.bRightTrigger >= 0x80 || beyond_half(g.sThumbLX) ||
             beyond_half(g.sThumbLY) || beyond_half(g.sThumbRX) || beyond_half(g.sThumbRY);
    const struct {
        WORD xbox;
        u32 ps4;
    } kButtons[] = {{XINPUT_GAMEPAD_A, kCross},          {XINPUT_GAMEPAD_B, kCircle},
                    {XINPUT_GAMEPAD_X, kSquare},         {XINPUT_GAMEPAD_Y, kTriangle},
                    {XINPUT_GAMEPAD_LEFT_SHOULDER, kL1}, {XINPUT_GAMEPAD_RIGHT_SHOULDER, kR1},
                    {XINPUT_GAMEPAD_LEFT_THUMB, kL3},    {XINPUT_GAMEPAD_RIGHT_THUMB, kR3},
                    {XINPUT_GAMEPAD_START, kOptions},
                    {XINPUT_GAMEPAD_DPAD_UP, kUp},       {XINPUT_GAMEPAD_DPAD_RIGHT, kRight},
                    {XINPUT_GAMEPAD_DPAD_DOWN, kDown},   {XINPUT_GAMEPAD_DPAD_LEFT, kLeft}};
    // The touch pad. d-pad up, as in the legacy build (the owner liked it): a finger on its left half
    // pressing it (draining smoke, neon, ... at any time; it stays d-pad up too). View (Back), the
    // owner's gesture of 26/11/2026: held = a finger resting on the pad (no press) that the right
    // stick moves while it is held, so a swipe is View held and the stick pushed (the stick is kept
    // from the game meanwhile); a short tap (under 250 ms, the stick left alone) = a press of the
    // pad on its right half for about 120 ms; d-pad up and View together = two fingers pressing
    // (the car scene with Reggie wants both halves held).
    ULONGLONG &view_from = d.view.from, &press_until = d.view.press_until, &view_last = d.view.last;
    bool &view_moved = d.view.moved, &view_in_pair = d.view.in_pair;
    u8& view_id = d.view.id;
    float &view_x = d.view.x, &view_y = d.view.y;
    const ULONGLONG now = GetTickCount64();
    const bool up = (g.wButtons & XINPUT_GAMEPAD_DPAD_UP) != 0, back = (g.wButtons & XINPUT_GAMEPAD_BACK) != 0;
    bool view_finger = false;
    if (!back) {
        view_in_pair = false;
    }
    if (up && back) {
        TwoFingers(out);
        view_from = 0;
        view_in_pair = true; // View held on from a pair is not a new hold, nor a tap (ninth review, B1)
    } else if (back && view_in_pair) {
        // View still held after the pair (d-pad up let go first): nothing until View goes up.
    } else {
        if (up) {
            out->buttons |= kTouchPad;
            if (out->touch == kNoTouch) {
                out->touch = kTouchLeft;
            }
        }
        if (back) {
            if (view_from == 0) {
                view_from = view_last = now;
                view_moved = false;
                view_id = NextFingerId();
                view_x = 960.0f, view_y = 471.0f;
            }
            const auto unit = [](SHORT v) {
                const float f = static_cast<float>(v) / 32767.0f;
                return std::fabs(f) < 0.2f ? 0.0f : std::clamp(f, -1.0f, 1.0f);
            };
            const float fx = unit(g.sThumbRX), fy = -unit(g.sThumbRY); // the pad's y grows downwards
            view_moved = view_moved || fx != 0.0f || fy != 0.0f;
            // The stick is the finger's speed, not its place: let go, the finger stays where it got
            // to (a place would bring it back to the middle, and the game would see no swipe or one
            // the other way: ninth review, R1). Full deflection crosses half the pad in a quarter
            // of a second.
            const float seconds = static_cast<float>(std::min<ULONGLONG>(now - view_last, 100)) / 1000.0f;
            view_last = now;
            view_x = std::clamp(view_x + fx * 3600.0f * seconds, 0.0f, 1919.0f);
            view_y = std::clamp(view_y + fy * 1760.0f * seconds, 0.0f, 942.0f);
            // View held still for a quarter of a second = the pad pressed and held, on its left half,
            // as d-pad up does (the game's "hold the touch pad" prompts, drain among them, show the
            // View picture: owner, 29/11/2026: "O simbolo de sugar do xbox também está completamente
            // errado": a held View did nothing). The stick moved: a finger again, no press.
            if (!view_moved && now - view_from >= 250) {
                out->buttons |= kTouchPad;
                if (out->touch == kNoTouch) {
                    out->touch = kTouchLeft;
                }
            } else if (out->fingers == 0) { // a Sony controller's own fingers, when there are any, stay (B2)
                out->fingers = 1;
                out->finger[0] = State::Finger{static_cast<u16>(view_x), static_cast<u16>(view_y), view_id};
            }
            view_finger = true;
        } else if (view_from != 0) {
            if (!view_moved && now - view_from < 250) {
                press_until = now + 120;
            }
            view_from = 0;
        }
        if (now < press_until) {
            out->buttons |= kTouchPad;
            if (out->touch == kNoTouch) {
                out->touch = kTouchRight;
            }
        }
    }
    for (const auto& b : kButtons) {
        if ((g.wButtons & b.xbox) != 0) {
            out->buttons |= b.ps4;
        }
    }
    StickPair(g.sThumbLX, g.sThumbLY, XINPUT_GAMEPAD_LEFT_THUMB_DEADZONE, &out->left_x, &out->left_y);
    StickPair(g.sThumbRX, g.sThumbRY, XINPUT_GAMEPAD_RIGHT_THUMB_DEADZONE, &out->right_x, &out->right_y);
    // xinput_log (tests): every read, the controller's own numbers beside what the game gets (owner,
    // 04/12/2026: the Xbox-style stick "catches" when turned fast, a DualSense does not).
    static const bool xinput_log = Config::Get().xinput_log;
    if (xinput_log) {
        static ULONGLONG last_ms = 0;
        static DWORD last_packet = 0;
        const ULONGLONG ms = Log::Milliseconds();
        LOG_INFO("host.gamepad", "xinput: +%llu ms, packet %lu (+%lu), left %6d %6d -> %3u %3u, right %6d %6d -> %3u %3u, "
                                 "buttons %#06x",
                 ms - last_ms, state.dwPacketNumber, state.dwPacketNumber - last_packet, g.sThumbLX, g.sThumbLY,
                 out->left_x, out->left_y, g.sThumbRX, g.sThumbRY, out->right_x, out->right_y, g.wButtons);
        last_ms = ms;
        last_packet = state.dwPacketNumber;
    }
    if (view_finger) { // the right stick is the finger while View is held
        out->right_x = out->right_y = 0x80;
    }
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

// ---- Bindings (gamepad.h) ----

constexpr Binding Key(int key) {
    return Binding{Input::kKey, {static_cast<u8>(key)}};
}

constexpr Binding Mouse(MouseButton button) {
    return Binding{Input::kMouseButton, {button}};
}

// Four keys: up, left, down, right.
constexpr Binding FourKeys(int up, int left, int down, int right) {
    return Binding{Input::kKeys,
                   {static_cast<u8>(up), static_cast<u8>(left), static_cast<u8>(down), static_cast<u8>(right)}};
}

} // namespace

// The owner's layout of the legacy build (gamepad.h). The numpad's face buttons, Esc and M come
// after the bindings the icons show.
Bindings DefaultBindings() {
    Bindings bindings{};
    const auto add = [&bindings](Control control, Binding binding) {
        for (Binding& place : bindings[static_cast<u32>(control)]) {
            if (place.input == Input::kNone) {
                place = binding;
                return;
            }
        }
    };
    add(Control::kCross, Key(VK_SPACE));
    add(Control::kCross, Key(VK_NUMPAD2));
    add(Control::kCircle, Key(VK_LSHIFT));
    add(Control::kCircle, Key(VK_NUMPAD6));
    add(Control::kSquare, Key('C'));
    add(Control::kSquare, Key(VK_NUMPAD4));
    add(Control::kTriangle, Key('F'));
    add(Control::kTriangle, Key(VK_NUMPAD8));
    add(Control::kL1, Key('Q'));
    add(Control::kR1, Key('E'));
    add(Control::kL2, Mouse(kMouseRight));
    add(Control::kR2, Mouse(kMouseLeft));
    add(Control::kL3, Key('U'));
    add(Control::kR3, Key('O'));
    add(Control::kOptions, Key(VK_RETURN));
    add(Control::kOptions, Key(VK_ESCAPE));
    add(Control::kOptions, Key('M'));
    add(Control::kDpad, FourKeys(VK_UP, VK_LEFT, VK_DOWN, VK_RIGHT));
    // The D-pad's down is also the game's strongest power; the arrow keys are far from the left
    // hand's keys, so V presses it too (the owner's choice, 29/11/2026).
    add(Control::kDown, Key('V'));
    add(Control::kLeftStick, FourKeys('W', 'A', 'S', 'D'));
    add(Control::kRightStick, Binding{Input::kMouseMove, {}});
    add(Control::kRightStick, FourKeys('I', 'J', 'K', 'L'));
    add(Control::kTouchPad, Key(VK_TAB));
    add(Control::kTouchPadLeft, Key('R'));
    add(Control::kTouchPadRight, Key('G'));
    add(Control::kSideways, Key('Z'));
    add(Control::kShake, Key('X'));
    add(Control::kFinger, Key('T'));
    return bindings;
}

namespace {

// ---- The bindings kept for the next start: <user_dir>\controls.ini (SaveBindings) ----
// "version 1" first, then a line per control: its name and its bindings in order, k<hex> a key,
// m<n> a mouse button, w<hex>.<hex>.<hex>.<hex> four keys (up, left, down, right; 00 none), move
// the mouse's movement. '#' starts a comment. A control the file leaves out keeps its default.
static_assert(kControls == 24, "kControlNames lists every control");
constexpr const char* kControlNames[kControls] = {"cross", "circle", "square", "triangle", "l1", "r1", "l2", "r2",
                                                  "l3", "r3", "options", "up", "right", "down", "left", "dpad",
                                                  "left_stick", "right_stick", "touch_pad", "touch_pad_left",
                                                  "touch_pad_right", "sideways", "shake", "finger"};

std::wstring BindingsPath() {
    const std::wstring& user_dir = Config::Get().user_dir;
    return user_dir.empty() ? std::wstring{} : user_dir + L"\\controls.ini";
}

bool ParseHex(std::string_view text, u8* out) {
    unsigned value = 0;
    const char* end = text.data() + text.size();
    const auto [stop, error] = std::from_chars(text.data(), end, value, 16);
    if (text.empty() || error != std::errc{} || stop != end || value > 0xFF) {
        return false;
    }
    *out = static_cast<u8>(value);
    return true;
}

bool ParseBinding(std::string_view word, Binding* out) {
    *out = Binding{};
    if (word == "move") {
        out->input = Input::kMouseMove;
        return true;
    }
    if (word.size() < 2) {
        return false;
    }
    const std::string_view rest = word.substr(1);
    switch (word[0]) {
    case 'k':
        out->input = Input::kKey;
        return ParseHex(rest, &out->code[0]) && out->code[0] != 0;
    case 'm':
        if (rest.size() != 1 || rest[0] < '0' || rest[0] > '0' + kMouseWheelDown) {
            return false;
        }
        out->input = Input::kMouseButton;
        out->code[0] = static_cast<u8>(rest[0] - '0');
        return true;
    case 'w': {
        out->input = Input::kKeys;
        size_t at = 0;
        for (u32 way = 0; way < 4; ++way) {
            const size_t end = way < 3 ? rest.find('.', at) : rest.size();
            if (end == std::string_view::npos || !ParseHex(rest.substr(at, end - at), &out->code[way])) {
                return false;
            }
            at = end + 1;
        }
        return true;
    }
    default: return false;
    }
}

std::string BindingText(const Binding& binding) {
    char text[24] = {};
    const auto code = [&binding](u32 i) { return static_cast<unsigned>(binding.code[i]); };
    switch (binding.input) {
    case Input::kKey: std::snprintf(text, sizeof(text), "k%02X", code(0)); break;
    case Input::kMouseButton: std::snprintf(text, sizeof(text), "m%u", code(0)); break;
    case Input::kKeys:
        std::snprintf(text, sizeof(text), "w%02X.%02X.%02X.%02X", code(0), code(1), code(2), code(3));
        break;
    case Input::kMouseMove: return "move";
    default: break;
    }
    return text;
}

// The bindings saved by SaveBindings; the defaults when there are none or the file is broken.
Bindings LoadBindings() {
    const std::wstring path = BindingsPath();
    std::FILE* file = path.empty() ? nullptr : _wfopen(path.c_str(), L"rb");
    if (file == nullptr) {
        LOG_INFO("host.gamepad", "keyboard and mouse: the default bindings (none saved)");
        return DefaultBindings();
    }
    std::string text;
    char chunk[4096];
    for (size_t got = 0; text.size() < 65536 && (got = std::fread(chunk, 1, sizeof(chunk), file)) > 0;) {
        text.append(chunk, got);
    }
    std::fclose(file);
    const auto space = [](char c) { return c == ' ' || c == '\t' || c == '\r'; };
    Bindings bindings = DefaultBindings();
    bool versioned = false;
    bool before_v = false; // a "version 1" file, written before V was bound to the D-pad's down
    u32 line_number = 0;
    for (size_t at = 0; at < text.size();) {
        const size_t end = std::min(text.find('\n', at), text.size());
        std::string_view line(text.data() + at, end - at);
        at = end + 1;
        ++line_number;
        line = line.substr(0, line.find('#'));
        std::vector<std::string_view> words;
        for (size_t w = 0; w < line.size();) {
            while (w < line.size() && space(line[w])) {
                ++w;
            }
            const size_t start = w;
            while (w < line.size() && !space(line[w])) {
                ++w;
            }
            if (w > start) {
                words.push_back(line.substr(start, w - start));
            }
        }
        if (words.empty()) {
            continue;
        }
        bool understood = false;
        if (!versioned) {
            understood = versioned = words.size() == 2 && words[0] == "version" && (words[1] == "1" || words[1] == "2");
            before_v = understood && words[1] == "1";
        } else {
            u32 control = kControls;
            for (u32 c = 0; c < kControls; ++c) {
                control = control == kControls && words[0] == kControlNames[c] ? c : control;
            }
            std::array<Binding, kMostBindings> list{};
            understood = control < kControls && words.size() - 1 <= kMostBindings;
            for (size_t i = 1; understood && i < words.size(); ++i) {
                understood = ParseBinding(words[i], &list[i - 1]);
            }
            if (understood) {
                bindings[control] = list;
            }
        }
        if (!understood) {
            LOG_WARN("host.gamepad", "%ls, line %u, is not understood: the default keyboard and mouse bindings",
                     path.c_str(), line_number);
            return DefaultBindings();
        }
    }
    if (!versioned) {
        LOG_WARN("host.gamepad", "%ls is empty: the default keyboard and mouse bindings", path.c_str());
        return DefaultBindings();
    }
    // A file of version 1 lists "down" with nothing, which would hide the new default: V is given
    // to it once, unless the player already uses V or bound "down" to something. The next save
    // writes version 2, and from then on the file is taken as it is.
    if (before_v && bindings[static_cast<u32>(Control::kDown)][0].input == Input::kNone) {
        const auto used = [&bindings](u8 key) {
            bool found = false;
            for (const auto& list : bindings) {
                for (const Binding& binding : list) {
                    found |= binding.input == Input::kKey && binding.code[0] == key;
                    for (const u8 code : binding.code) {
                        found |= binding.input == Input::kKeys && code == key;
                    }
                }
            }
            return found;
        };
        // The owner had put V in the place of the down arrow: then the arrow is the second key.
        const u8 second = !used('V') ? u8{'V'} : !used(VK_DOWN) ? u8{VK_DOWN} : u8{0};
        if (second != 0) {
            bindings[static_cast<u32>(Control::kDown)][0] = Key(second);
            LOG_INFO("host.gamepad", "keyboard: %s is added to the D-pad's down (a bindings file from before it had two keys)",
                     second == 'V' ? "V" : "the down arrow");
        }
    }
    LOG_INFO("host.gamepad", "keyboard and mouse: the bindings saved in %ls", path.c_str());
    return bindings;
}

struct BindingTable {
    std::mutex lock;
    Bindings bindings = LoadBindings();
    std::atomic<u32> version{1};
};

BindingTable& Table() {
    static BindingTable table;
    return table;
}

// The PS4 button each control presses (L2 and R2 through their triggers), in Control's order; 0:
// read apart (the whole d-pad, the sticks, the touch pad and the poses).
static_assert(kControls == 24, "kButtonOf lists every control");
constexpr u32 kButtonOf[kControls] = {kCross, kCircle, kSquare, kTriangle, kL1, kR1, kL2, kR2, kL3, kR3, kOptions,
                                      kUp, kRight, kDown, kLeft, 0, 0, 0, 0, 0, 0, 0, 0, 0};

void PressButton(State* out, u32 button) {
    if (button == kL2) {
        out->l2 = 0xFF;
    } else if (button == kR2) {
        out->r2 = 0xFF;
    } else {
        out->buttons |= button;
    }
}

// Whether one of the single keys bound to `control` is down.
bool KeyHeld(const Bindings& bindings, Control control) {
    for (const Binding& binding : bindings[static_cast<u32>(control)]) {
        if (binding.input == Input::kKey && Down(binding.code[0])) {
            return true;
        }
    }
    return false;
}

// Which ways (up, left, down, right) of `control`'s four-key bindings are down, into `ways`.
void WaysHeld(const Bindings& bindings, Control control, bool ways[4]) {
    for (const Binding& binding : bindings[static_cast<u32>(control)]) {
        if (binding.input != Input::kKeys) {
            continue;
        }
        for (u32 i = 0; i < 4; ++i) {
            ways[i] = ways[i] || (binding.code[i] != 0 && Down(binding.code[i]));
        }
    }
}

// The icon of a key (assets\button-icons\keys) by its virtual-key code; empty for one with none.
// The punctuation keys are named as on the US layout. The numpad's Enter has no code of its own
// (Windows gives it Enter's), so key_NumEnter is not named here.
std::string KeyIcon(u8 key) {
    if ((key >= 'A' && key <= 'Z') || (key >= '0' && key <= '9')) {
        return std::string("key_") + static_cast<char>(key);
    }
    if (key >= VK_F1 && key <= VK_F12) {
        return "key_F" + std::to_string(key - VK_F1 + 1);
    }
    if (key >= VK_NUMPAD0 && key <= VK_NUMPAD9) {
        return "key_Num" + std::to_string(key - VK_NUMPAD0);
    }
    static constexpr struct {
        u8 key;
        const char* name;
    } kNames[] = {{VK_SPACE, "Space"},       {VK_RETURN, "Enter"},     {VK_ESCAPE, "Esc"},
                  {VK_TAB, "Tab"},           {VK_BACK, "Backspace"},   {VK_CAPITAL, "Caps"},
                  {VK_LSHIFT, "LShift"},     {VK_SHIFT, "LShift"},     {VK_RSHIFT, "RShift"},
                  {VK_LCONTROL, "LCtrl"},    {VK_CONTROL, "LCtrl"},    {VK_RCONTROL, "RCtrl"},
                  {VK_LMENU, "LAlt"},        {VK_MENU, "LAlt"},        {VK_RMENU, "RAlt"},
                  {VK_INSERT, "Insert"},     {VK_DELETE, "Delete"},    {VK_HOME, "Home"},
                  {VK_END, "End"},           {VK_PRIOR, "PageUp"},     {VK_NEXT, "PageDown"},
                  {VK_ADD, "NumPlus"},       {VK_SUBTRACT, "NumMinus"}, {VK_OEM_MINUS, "Minus"},
                  {VK_OEM_PLUS, "Equals"},   {VK_OEM_COMMA, "Comma"},  {VK_OEM_PERIOD, "Period"},
                  {VK_OEM_2, "Slash"},       {VK_OEM_1, "Semicolon"},  {VK_OEM_7, "Quote"},
                  {VK_OEM_4, "LBracket"},    {VK_OEM_6, "RBracket"},   {VK_OEM_5, "Backslash"},
                  {VK_OEM_3, "Grave"},       {VK_UP, "Up"},            {VK_DOWN, "Down"},
                  {VK_LEFT, "Left"},         {VK_RIGHT, "Right"}};
    for (const auto& n : kNames) {
        if (n.key == key) {
            return std::string("key_") + n.name;
        }
    }
    return {};
}

// The icon of one binding; empty for one with none (four keys other than W A S D and the arrows).
std::string BindingIcon(const Binding& binding) {
    const auto four = [&binding](int up, int left, int down, int right) {
        return binding.code[0] == up && binding.code[1] == left && binding.code[2] == down && binding.code[3] == right;
    };
    static constexpr const char* kMouseNames[] = {"mouse_left", "mouse_right",    "mouse_middle",    "mouse_4",
                                                  "mouse_5",    "mouse_wheel_up", "mouse_wheel_down"};
    switch (binding.input) {
    case Input::kKey: return KeyIcon(binding.code[0]);
    case Input::kMouseButton: return binding.code[0] < std::size(kMouseNames) ? kMouseNames[binding.code[0]] : "";
    case Input::kKeys:
        if (four('W', 'A', 'S', 'D')) {
            return "move_WASD";
        }
        return four(VK_UP, VK_LEFT, VK_DOWN, VK_RIGHT) ? "move_Arrows" : "";
    case Input::kMouseMove: return "mouse_move";
    default: return {};
    }
}

// True when one of the keys it reads is down (the hands used last). The poses' keys (kSideways,
// kShake, kFinger) are Read's.
bool ReadKeyboard(State* out, const Bindings& bindings) {
    if (!Window::Focused()) {
        return false;
    }
    bool any = false;
    const auto held = [&bindings, &any](Control control) {
        const bool down = KeyHeld(bindings, control);
        any = any || down;
        return down;
    };
    const auto ways_held = [&bindings, &any](Control control, bool ways[4]) {
        WaysHeld(bindings, control, ways);
        any = any || ways[0] || ways[1] || ways[2] || ways[3];
    };
    for (u32 c = 0; c < kControls; ++c) {
        if (kButtonOf[c] != 0 && held(static_cast<Control>(c))) {
            PressButton(out, kButtonOf[c]);
        }
    }
    bool pad[4] = {};
    ways_held(Control::kDpad, pad);
    static constexpr u32 kPadButtons[4] = {kUp, kLeft, kDown, kRight};
    for (u32 i = 0; i < 4; ++i) {
        out->buttons |= pad[i] ? kPadButtons[i] : 0;
    }
    // The touch pad: the game wants a finger on it (where it presses), not only the click (in the
    // water, "return to shore" is a press of the pad).
    const bool touch_left = held(Control::kTouchPadLeft), touch_right = held(Control::kTouchPadRight);
    const bool touch_middle = held(Control::kTouchPad);
    if (touch_left && touch_right) {
        TwoFingers(out); // both halves at once
    }
    const u8 touch = touch_left ? kTouchLeft : touch_right ? kTouchRight : touch_middle ? kTouchMiddle : kNoTouch;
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
    bool move[4] = {};
    ways_held(Control::kLeftStick, move);
    const s32 keys_x = (move[3] ? 1 : 0) - (move[1] ? 1 : 0);
    const s32 keys_y = (move[2] ? 1 : 0) - (move[0] ? 1 : 0);
    if (keys_x != 0 || keys_y != 0) {
        // On the pause menu's map a key is the stick pushed all the way, and the map flies (owner,
        // 26/11/2026): there the push is the "map" speed of the controls window.
        // Only once a key has been held for a fifth of a second: a tap is still a full push, which
        // is what the pause menu's other pages may need to move from one item to the next.
        static std::atomic<ULONGLONG> held_since{0};
        const ULONGLONG tick_now = GetTickCount64();
        if (tick_now - g_keys_moving.load(std::memory_order_relaxed) > 100) {
            held_since.store(tick_now, std::memory_order_relaxed); // the keys were up: a new press starts now
        }
        const ULONGLONG since = held_since.load(std::memory_order_relaxed);
        g_keys_moving.store(tick_now, std::memory_order_relaxed);
        const bool slow = g_menu_in_front.load(std::memory_order_relaxed) == DebugMoment::kMenuPausePanel &&
                          tick_now - since >= 200;
        const float full = slow ? 128.0f * std::min(SpeedFactor(3), 1.0f) : 128.0f;
        const float reach = keys_x != 0 && keys_y != 0 ? full * 0.70710678f : full;
        const auto place = [reach](s32 sign) -> u8 {
            const s32 value = 0x80 + static_cast<s32>(std::lround(static_cast<float>(sign) * reach));
            return static_cast<u8>(value < 0 ? 0 : value > 0xFF ? 0xFF : value);
        };
        out->left_x = place(keys_x);
        out->left_y = place(keys_y);
    }
    bool look[4] = {};
    ways_held(Control::kRightStick, look);
    out->right_x = axis(look[1], look[3], out->right_x);
    out->right_y = axis(look[0], look[2], out->right_y);
    return any;
}

// The mouse held by the window: while playing, its movement since the last read turns the game's
// camera directly (MouseCamera); in menus and scenes it tilts the right stick (the game turns at a
// speed set by the tilt). Its buttons press what they are bound to (the left one R2, fire; the
// right one L2, aim). Its wheel zooms the pause menu's map, held or not (below). True while one of
// its buttons is down (the window holding it).
bool ReadMouse(State* out, bool aim_pose, s32* pose_dx, s32* pose_dy, const Bindings& bindings) {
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
        if (!InputTape::Replaying()) { // a replay turns the camera itself: a hand on the mouse stays out of it
            MouseCamera::AddMotion(dx, dy);
        }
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
    for (u32 c = 0; c < kControls; ++c) {
        for (const Binding& binding : bindings[c]) {
            if (binding.input == Input::kMouseButton && kButtonOf[c] != 0 && binding.code[0] < 32 &&
                ((buttons >> binding.code[0]) & 1) != 0) {
                PressButton(out, kButtonOf[c]);
            }
        }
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
// counts taken for aiming while one of them is held, or while `spray_aim` (the spray can's painting
// on the screen with the keyboard and mouse: the pose stays as aimed with no key held).
void MakePose(State* out, bool key_sideways, bool key_shake, s32 mouse_dx, s32 mouse_dy, bool spray_aim) {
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
        // A notice on the screen too (the owner, 21/11/2026: the log is not where a player looks).
        Notice::Show(p.pad_mode ? L"Controller motion sensor: ON\n"
                                  L"Hold A = sideways   •   Hold X = shake   •   right stick = aim\n"
                                  L"(L3 + R3 turns it off)"
                                : L"Controller motion sensor: OFF\n(L3 + R3 turns it on again)",
                     p.pad_mode ? 4000u : 2500u);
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
    if (!sideways && !shake && p.roll < 0.01f && !p.pad_mode && !spray_aim) {
        p.yaw = p.pitch = p.roll = 0.0f; // back at rest: the next pose starts flat and straight
        p.last_q[0] = p.last_q[1] = p.last_q[2] = 0.0f;
        p.last_q[3] = 1.0f;
        return;
    }
    constexpr float kRadiansPerCount = 2.5f * kPi / 180.0f / 100.0f; // the mouse: 2.5 degrees per 100 counts
    constexpr float kRadiansPerSecond = 35.0f * kPi / 180.0f;        // the stick, pushed all the way
    // The speeds of the controls window: the mouse as when aiming, the stick its own.
    const float by_mouse = kRadiansPerCount * SpeedFactor(1), by_stick = kRadiansPerSecond * SpeedFactor(2);
    p.yaw -= by_mouse * static_cast<float>(mouse_dx) + by_stick * aim_x * dt;
    p.pitch -= by_mouse * static_cast<float>(mouse_dy) + by_stick * aim_y * dt;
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

// pad_script: the presses it lists, read from the setting once. "touch2" is not a button: two
// fingers on the touch pad, pressing it (the scenes that ask for both halves).
constexpr u32 kScriptTwoFingers = 0x80000000;
// A swipe: one finger on the touch pad (no press) moved in a straight line over the entry's time,
// on the PS4's grid (0..1919 across, 0..942 down). "swipe=x0/y0/x1/y1" gives the line;
// "swipeleft", "swiperight", "swipeup" and "swipedown" cross the whole pad through its middle.
constexpr u32 kScriptSwipe = 0x40000000;
// "sideways" and "shake": the spray can's two motions, as the keyboard's Z and X held (MakePose).
constexpr u32 kScriptSideways = 0x20000000, kScriptShake = 0x10000000;
struct Press {
    u64 from_ms, to_ms;
    u32 button;
    bool l2, r2;
    float x0 = 0, y0 = 0, x1 = 0, y1 = 0; // a swipe's line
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
            {L"l2", kL2},       {L"r2", kR2},         {L"l3", kL3},             {L"r3", kR3},
            {L"touch2", kScriptTwoFingers}, {L"sideways", kScriptSideways}, {L"shake", kScriptShake}};
        struct Line {
            const wchar_t* name;
            float x0, y0, x1, y1;
        };
        static constexpr Line kSwipes[] = {{L"swipeleft", 1700, 471, 200, 471},
                                           {L"swiperight", 220, 471, 1720, 471},
                                           {L"swipeup", 960, 860, 960, 80},
                                           {L"swipedown", 960, 80, 960, 860}};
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
            const u64 from = static_cast<u64>(second * 1000.0);
            Press swipe{from, from + ms, kScriptSwipe, false, false};
            bool is_swipe = false;
            for (const Line& line : kSwipes) {
                if (button == line.name) {
                    swipe.x0 = line.x0, swipe.y0 = line.y0, swipe.x1 = line.x1, swipe.y1 = line.y1;
                    is_swipe = true;
                }
            }
            if (button.starts_with(L"swipe=") &&
                std::swscanf(button.c_str() + 6, L"%f/%f/%f/%f", &swipe.x0, &swipe.y0, &swipe.x1, &swipe.y1) == 4) {
                is_swipe = true;
            }
            if (is_swipe) {
                list.push_back(swipe);
                continue;
            }
            const Name* found = nullptr;
            for (const Name& n : kNames) {
                found = found == nullptr && button == n.name ? &n : found;
            }
            if (found == nullptr) {
                LOG_WARN("host.gamepad", "pad_script: unknown button '%ls'", button.c_str());
                continue;
            }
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
    static std::mutex lock;
    static int holders = 0; // the questions open now
    std::lock_guard guard(lock);
    holders = held ? holders + 1 : std::max(holders - 1, 0);
    g_held_by_system.store(holders > 0 ? 1 : 2);
}

bool AtRestForGame(const State& now) {
    int held = g_held_by_system.load();
    if (held == 2 && now.buttons == 0 && now.l2 < kTriggerPressed && now.r2 < kTriggerPressed) {
        g_held_by_system.compare_exchange_strong(held, 0);
        return false;
    }
    return held != 0;
}

void NoteOptionsPageDrawn() {
    g_options_page_drawn.store(GetTickCount64(), std::memory_order_relaxed);
}

void NoteSprayPrompt(bool motion) {
    (motion ? g_spray_motion_drawn : g_spray_r2_drawn).store(GetTickCount64(), std::memory_order_relaxed);
}

Family IconFamily() {
    return static_cast<Family>(g_family.load(std::memory_order_relaxed));
}

std::string XboxIconName(Control control) {
    switch (control) {
    case Control::kCross: return "xbox_a";
    case Control::kCircle: return "xbox_b";
    case Control::kSquare: return "xbox_x";
    case Control::kTriangle: return "xbox_y";
    case Control::kL1: return "xbox_lb";
    case Control::kR1: return "xbox_rb";
    case Control::kL2: return "xbox_lt";
    case Control::kR2: return "xbox_rt";
    case Control::kL3: case Control::kLeftStick: return "xbox_ls";
    case Control::kR3: case Control::kRightStick: return "xbox_rs";
    case Control::kOptions: return "xbox_menu";
    case Control::kTouchPad: return "xbox_view";
    case Control::kDpad: return "xbox_dpad";
    case Control::kUp: return "xbox_up";
    case Control::kDown: return "xbox_down";
    case Control::kLeft: return "xbox_left";
    case Control::kRight: return "xbox_right";
    default: return {};
    }
}

bool KeyboardMouseLast() {
    return IconFamily() == Family::kKeyboardMouse;
}

Bindings CurrentBindings() {
    BindingTable& table = Table();
    std::lock_guard guard(table.lock);
    return table.bindings;
}

Speeds CurrentSpeeds() {
    ReadSpeeds();
    return Speeds{g_speed[0].load(), g_speed[1].load(), g_speed[2].load(), g_speed[3].load()};
}

void SetSpeeds(const Speeds& speeds) {
    ReadSpeeds();
    const u32 values[4] = {speeds.mouse, speeds.mouse_aim, speeds.spray_stick, speeds.map_keys};
    std::string text = "# Second Son Native: the speeds chosen in the controls window (F1), in percent.\n";
    for (u32 i = 0; i < 4; ++i) {
        g_speed[i].store(std::clamp(values[i], kSpeedLowest, kSpeedHighest), std::memory_order_relaxed);
        text += std::string(kSpeedNames[i]) + "=" + std::to_string(g_speed[i].load()) + "\n";
    }
    if (std::FILE* file = _wfopen(SpeedsPath().c_str(), L"wb")) {
        std::fwrite(text.data(), 1, text.size(), file);
        std::fclose(file);
    }
}

void SetBindings(const Bindings& bindings) {
    BindingTable& table = Table();
    std::lock_guard guard(table.lock);
    table.bindings = bindings;
    LOG_INFO("host.gamepad", "keyboard and mouse bindings changed (version %u)", ++table.version);
}

u32 BindingsVersion() {
    return Table().version.load();
}

bool SaveBindings(const Bindings& bindings) {
    const std::wstring path = BindingsPath();
    if (path.empty()) {
        LOG_WARN("host.gamepad", "no user_dir: the keyboard and mouse bindings last until the port closes");
        return false;
    }
    std::string text = "# Second Son Native: the keyboard and mouse bindings chosen in the controls window (F1).\n"
                       "# Written by the port; a broken file means the default bindings.\n"
                       "version 2\n";
    for (u32 c = 0; c < kControls; ++c) {
        text += kControlNames[c];
        for (const Binding& binding : bindings[c]) {
            if (binding.input == Input::kNone) {
                break;
            }
            text += ' ' + BindingText(binding);
        }
        text += '\n';
    }
    // Written beside it and then put in its place: a crash halfway leaves the old file whole.
    const std::wstring temporary = path + L".new";
    std::FILE* file = _wfopen(temporary.c_str(), L"wb");
    bool written = file != nullptr && std::fwrite(text.data(), 1, text.size(), file) == text.size();
    written = file != nullptr && std::fclose(file) == 0 && written;
    written = written && MoveFileExW(temporary.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING) != 0;
    if (!written) {
        LOG_WARN("host.gamepad", "%ls could not be written (error %lu): the bindings last until the port closes",
                 path.c_str(), GetLastError());
    }
    return written;
}

std::string IconName(Control control) {
    const Bindings bindings = CurrentBindings();
    // A direction of the d-pad: the key the controls window shows on its row comes first (the
    // d-pad's own four keys), then the direction's extra keys. The other order showed the arrow
    // for a down the owner had bound to V (04/12/2026: "troquei a seta pra baixo ... n ta marcando").
    static constexpr Control kWays[4] = {Control::kUp, Control::kLeft, Control::kDown, Control::kRight};
    for (u32 way = 0; way < 4; ++way) {
        if (kWays[way] != control) {
            continue;
        }
        for (const Binding& binding : bindings[static_cast<u32>(Control::kDpad)]) {
            std::string name = binding.input == Input::kKeys ? KeyIcon(binding.code[way]) : std::string{};
            if (!name.empty()) {
                return name;
            }
        }
    }
    for (const Binding& binding : bindings[static_cast<u32>(control)]) {
        std::string name = BindingIcon(binding);
        if (!name.empty()) {
            return name;
        }
    }
    return {};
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

// What Read gave the game lately, a line for each change (a stick or trigger counts as changed
// when it moved by a tenth of its range).
struct RecentState {
    u64 ms;
    State state;
};
static std::mutex g_recent_lock;
static std::deque<RecentState> g_recent;

static void NoteRecent(const State& now) {
    std::lock_guard guard(g_recent_lock);
    if (!g_recent.empty()) {
        const State& last = g_recent.back().state;
        const auto close_to = [](u8 a, u8 b) { return (a > b ? a - b : b - a) < 24; };
        if (last.buttons == now.buttons && last.fingers == now.fingers && close_to(last.left_x, now.left_x) &&
            close_to(last.left_y, now.left_y) && close_to(last.right_x, now.right_x) && close_to(last.right_y, now.right_y) &&
            close_to(last.l2, now.l2) && close_to(last.r2, now.r2)) {
            return;
        }
    }
    g_recent.push_back(RecentState{Log::Milliseconds(), now});
    if (g_recent.size() > 600) {
        g_recent.pop_front();
    }
}

std::string RecentInput() {
    std::string text = "ms in the run: buttons (PS4 bits: 0x1 L3, 0x2 R3, 0x8 Options, 0x10 up, 0x20 right, 0x40 down, "
                       "0x80 left, 0x100 L2, 0x200 R2, 0x400 L1, 0x800 R1, 0x1000 triangle, 0x2000 circle, 0x4000 cross, "
                       "0x8000 square, 0x100000 touch pad), left stick x y, right stick x y (128 = centre), L2, R2, "
                       "fingers on the touch pad\n";
    std::lock_guard guard(g_recent_lock);
    for (const RecentState& r : g_recent) {
        char line[160];
        std::snprintf(line, sizeof(line), "%9llu: buttons %#08x, left %3u %3u, right %3u %3u, L2 %3u, R2 %3u, fingers %u\n",
                      r.ms, r.state.buttons, r.state.left_x, r.state.left_y, r.state.right_x, r.state.right_y,
                      r.state.l2, r.state.r2, r.state.fingers);
        text += line;
    }
    return text;
}

void Read(State* out) {
    *out = State{};
    Devices& d = GetDevices();
    std::lock_guard guard(d.lock);
    DualSense::Reading pad;
    bool sensor = false;
    const bool sony = DualSense::Read(&pad);
    // Whether the Sony controller itself was used (before an Xbox-style one adds to the state).
    State sony_state{};
    if (sony) {
        sony_state.buttons = pad.buttons;
        sony_state.left_x = pad.left_x, sony_state.left_y = pad.left_y;
        sony_state.right_x = pad.right_x, sony_state.right_y = pad.right_y;
        sony_state.l2 = pad.l2, sony_state.r2 = pad.r2;
    }
    const bool sony_used = sony && (PadUsed(sony_state) || pad.fingers != 0);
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
        const State sony_part = *out;
        ReadController(d, out);
        out->buttons |= buttons;
        // An Xbox-style controller at rest takes nothing from the Sony one: its sticks only where
        // they are pushed, the triggers the further pressed of the two (ninth review, B2).
        if (out->left_x == 0x80 && out->left_y == 0x80) {
            out->left_x = sony_part.left_x, out->left_y = sony_part.left_y;
        }
        if (out->right_x == 0x80 && out->right_y == 0x80) {
            out->right_x = sony_part.right_x, out->right_y = sony_part.right_y;
        }
        out->l2 = std::max(out->l2, sony_part.l2);
        out->r2 = std::max(out->r2, sony_part.r2);
    } else {
        ReadController(d, out);
    }
    // At the first read: with no controller at all (no Sony controller read, no Xbox-style one in a
    // slot), the keys are what the player has, so their pictures show from the start.
    static bool first_read = true;
    if (first_read) {
        first_read = false;
        const Family first = sony ? Family::kSony : d.slot >= 0 ? Family::kXbox : Family::kKeyboardMouse;
        g_family.store(static_cast<u8>(first), std::memory_order_relaxed);
    }
    const Bindings bindings = CurrentBindings();
    const bool keyboard_used = ReadKeyboard(out, bindings);
    // Z held: the controller sideways; X held: shaking it (only when no Sony controller has its own
    // sensor). The mouse aims the pose while either is held, and the camera once both are let go.
    const bool sideways_held = Window::Focused() && KeyHeld(bindings, Control::kSideways);
    const bool shake_held = Window::Focused() && KeyHeld(bindings, Control::kShake);
    const bool key_sideways = !sensor && sideways_held;
    const bool key_shake = !sensor && shake_held;
    // The spray can's painting on the screen (SprayOn) with the keyboard and mouse in use: the mouse
    // aims the can with no key held (the camera is the game's own there).
    const bool spray = !sensor && SprayOn();
    const bool spray_aim = spray && IconFamily() == Family::kKeyboardMouse; // as the prompt pictures show it
    // T held: a finger on the touch pad (no press), moved by the mouse; it starts in the middle.
    static float finger_x = 960.0f, finger_y = 471.0f;
    static bool finger_down = false;
    const bool finger = Window::Focused() && KeyHeld(bindings, Control::kFinger);
    s32 taken_dx = 0, taken_dy = 0;
    const bool clicked = ReadMouse(out, key_sideways || key_shake || finger || spray_aim, &taken_dx, &taken_dy, bindings);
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
    const bool keys_used = keyboard_used || clicked || finger || sideways_held || shake_held;
    static bool sony_before = false, xbox_before = false, keys_before = false;
    const bool xbox_used = d.used;
    // One controller seen twice (a Sony controller through DS4Windows or Steam Input is also an
    // XInput one) reports a press on both, a frame or two apart: the other controller family can
    // take over only 300 ms after a change (ninth review, R2).
    static ULONGLONG family_at = 0;
    const ULONGLONG family_now = GetTickCount64();
    const Family family = IconFamily();
    const bool settled = family_now - family_at >= 300;
    // A press held while the hold-off rejects it takes over once it is over (tenth review, R5).
    static bool sony_pending = false, xbox_pending = false;
    sony_pending = sony_used && (!sony_before || sony_pending);
    xbox_pending = xbox_used && (!xbox_before || xbox_pending);
    const auto take = [&](Family to) {
        if (family != to) { // the hold-off starts only on a real change
            g_family.store(static_cast<u8>(to), std::memory_order_relaxed);
            family_at = family_now;
        }
    };
    if (keys_used && !keys_before) {
        take(Family::kKeyboardMouse);
        sony_pending = xbox_pending = false;
    } else if (sony_pending && (family != Family::kXbox || settled)) {
        take(Family::kSony);
        sony_pending = false;
    } else if (xbox_pending && (family != Family::kSony || settled)) {
        take(Family::kXbox);
        xbox_pending = false;
    }
    sony_before = sony_used;
    xbox_before = xbox_used;
    keys_before = keys_used;
    // The pause menu's OPTIONS page (owner, 21/11/2026: the key rebinding belongs where the game's
    // own options are, and only there). The renderer tells when the game draws that page (the
    // programs of its controller picture, NoteOptionsPageDrawn), so the hint follows the screen
    // itself, whatever led there. While it is on the screen and the keyboard and mouse were used
    // last, a hint at the bottom left names F1 (the controls window).
    // Since 26/11/2026 the game's own menu state says it too (the id of the menu in front, read
    // every 50 ms): the pictures' addresses the renderer goes by change from session to session,
    // and the hint had stopped showing (owner, 26/11).
    {
        // Read is called by the game, by the controls window and by the port's question windows,
        // each on its own thread: what is kept between calls is atomic.
        static std::atomic<ULONGLONG> menu_read{0};
        static std::atomic<bool> menu_is_options{false};
        const ULONGLONG tick = GetTickCount64();
        ULONGLONG read_before = menu_read.load(std::memory_order_relaxed);
        if (tick - read_before >= 50 && menu_read.compare_exchange_strong(read_before, tick)) {
            const u64 menu = DebugMoment::ForegroundMenuId();
            const bool options_now = menu == DebugMoment::kMenuOptions || menu == DebugMoment::kMenuOptionsAlternate;
            if (options_now != menu_is_options) {
                LOG_INFO("host.gamepad", "the game's OPTIONS page %s (menu id %#llx)", options_now ? "is in front" : "closed",
                         menu);
            }
            menu_is_options = options_now;
            g_menu_in_front.store(menu, std::memory_order_relaxed);
        }
        // Only the game's menu state decides. The pictures' addresses (NoteOptionsPageDrawn) also
        // match other textures that land on them: the hint showed in the middle of play (owner,
        // 26/11/2026, at the D.U.P. checkpoint).
        const bool options_page = menu_is_options;
        // The spray can's painting (owner, 28/11/2026: "se tem que avisar na tela"): the keys that
        // stand for the controller's motion, by the hands in use; a Sony controller has its own
        // sensor and needs none. Both hints share the one place at the bottom left.
        static std::atomic<u8> hint_kind{0}; // 0 none, 1 F1, 2 spray (keyboard), 3 spray (Xbox)
        const Family family = IconFamily();
        const u8 kind = options_page && KeyboardMouseLast()               ? 1
                        // The keyboard's line is off unless spray_hint asks for it: the game's own
                        // pictures show the keys now (owner, 04/12/2026: "Não acho que é necessario
                        // o popup de aviso pro spray, ja ta mostrando no jogo").
                        : spray && family == Family::kKeyboardMouse && Config::Get().spray_hint ? 2
                        : spray && family == Family::kXbox && !GetPose().pad_mode ? 3
                                                                          : 0;
        if (kind != hint_kind.load(std::memory_order_relaxed)) {
            hint_kind.store(kind, std::memory_order_relaxed);
            if (kind == 1) {
                Notice::ShowHint(L"F1   Keyboard controls");
            } else if (kind == 2) {
                const std::wstring text = L"Spray can:   hold " + HintName(IconName(Control::kSideways)) +
                                          L" = sideways   •   hold " + HintName(IconName(Control::kShake)) +
                                          L" = shake   •   mouse = aim   •   " +
                                          HintName(IconName(Control::kR2)) + L" = spray";
                Notice::ShowHint(text.c_str());
            } else if (kind == 3) {
                Notice::ShowHint(L"Spray can:  press L3 + R3 together for the motion sensor");
            } else {
                Notice::HideHint();
            }
        }
    }
    // Tests (pad_spray_aim): from that second, while the painting is on and the mouse aims it, the
    // mouse is moved in a slow circle, as counts of the real mouse (one turn in 4 s, 6 counts a read).
    if (const u32 aim_test = Config::Get().pad_spray_aim;
        aim_test != 0 && spray_aim && Log::Milliseconds() >= 1000ull * aim_test) {
        // Rows: across and back every 2.5 s (the aim stops at the sheet's edges), a little lower each
        // row for 12 rows, then 12 rows going up: every part of a stencil gets paint (a circle
        // or a spiral left the same patch out every time: 03/12/2026).
        const u64 row = Log::Milliseconds() / 2500;
        taken_dx += (row % 2 == 0) ? 10 : -10;
        taken_dy += (row % 24 < 12) ? 1 : -1;
    }
    bool script_sideways = false, script_shake = false; // pad_script: "sideways" and "shake"
    if (!Config::Get().pad_script.empty()) {
        const u64 ms = Log::Milliseconds();
        for (const Press& press : ScriptedPresses()) {
            if (ms >= press.from_ms && ms < press.to_ms) {
                script_sideways = script_sideways || press.button == kScriptSideways;
                script_shake = script_shake || press.button == kScriptShake;
            }
        }
    }
    if (!sensor) {
        MakePose(out, key_sideways || script_sideways, key_shake || script_shake, taken_dx, taken_dy, spray_aim);
    }
    // pad_rebind_at (a test): at that second the Circle control gets the B key as its first binding,
    // as a change in the controls window (F1) would: the button pictures must follow at once.
    if (const u32 rebind = Config::Get().pad_rebind_at; rebind != 0 && Log::Milliseconds() >= 1000ull * rebind) {
        static bool done = false;
        if (!done) {
            done = true;
            Bindings changed = CurrentBindings();
            changed[static_cast<size_t>(Control::kCircle)][0] = Binding{};
            changed[static_cast<size_t>(Control::kCircle)][0].input = Input::kKey;
            changed[static_cast<size_t>(Control::kCircle)][0].code[0] = 'B';
            SetBindings(changed);
        }
    }
    const u32 walk = Config::Get().pad_walk; // test runs without hands: walk and look around
    const u32 walk_until = Config::Get().pad_walk_until; // ... and stop at this second (0: never)
    if (walk != 0 && Log::Milliseconds() >= 1000ull * walk &&
        (walk_until == 0 || Log::Milliseconds() < 1000ull * walk_until)) {
        out->left_y = 0x00;
        out->right_x = 0xB0;
    }
    const u32 strafe = Config::Get().pad_strafe; // test runs: the left stick fully right (or left) for a while, once
    if (strafe != 0) {
        const u64 ms = Log::Milliseconds();
        const u32 again = Config::Get().pad_strafe_every; // ... or again every this many seconds, the other way each time
        const u64 since = ms - 1000ull * strafe;
        const u64 time = again != 0 ? since / (1000ull * again) : 0;
        if (ms >= 1000ull * strafe && (again != 0 ? since % (1000ull * again) : since) < Config::Get().pad_strafe_ms) {
            out->left_x = Config::Get().pad_strafe_left != (time % 2 == 1) ? 0x00 : 0xFF;
        }
    }
    const u32 drift_at = Config::Get().pad_drift_at; // test runs: a very slow pan from this second on
    if (drift_at != 0 && Config::Get().pad_drift != 0) {
        static u64 drift_last_us = 0;
        const u64 us = Log::Microseconds();
        if (us >= 1'000'000ull * drift_at && drift_last_us != 0) {
            const float degrees = static_cast<float>(Config::Get().pad_drift) / 1000.0f *
                                  static_cast<float>(us - drift_last_us) / 1'000'000.0f;
            MouseCamera::AddPan(degrees * 3.14159265f / 180.0f);
        }
        drift_last_us = us;
    }
    const u32 turn = Config::Get().pad_turn; // test runs without hands: turn the camera once
    if (turn != 0) {
        const u64 ms = Log::Milliseconds();
        const u32 again = Config::Get().pad_turn_every; // ... or again every this many seconds after it
        const u64 since = ms - 1000ull * turn;
        if (ms >= 1000ull * turn &&
            (again != 0 ? since % (1000ull * again) : since) < Config::Get().pad_turn_ms) {
            out->right_x = Config::Get().pad_turn_left ? 0x00 : 0xFF;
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
                if (press.button == kScriptTwoFingers) {
                    TwoFingers(out);
                    continue;
                }
                if (press.button == kScriptSideways || press.button == kScriptShake) {
                    continue; // taken by MakePose above
                }
                if (press.button == kScriptSwipe) { // one touch (id 0x70) along the swipe's line
                    const float done = static_cast<float>(ms - press.from_ms) /
                                       static_cast<float>(std::max<u64>(press.to_ms - press.from_ms, 1));
                    const float x = press.x0 + (press.x1 - press.x0) * done, y = press.y0 + (press.y1 - press.y0) * done;
                    out->fingers = 1;
                    out->finger[0] = State::Finger{static_cast<u16>(std::clamp(x, 0.0f, 1919.0f)),
                                                   static_cast<u16>(std::clamp(y, 0.0f, 942.0f)),
                                                   static_cast<u8>(0x70 + (press.from_ms / 50) % 16)}; // its own number per swipe
                    continue;
                }
                out->buttons |= press.button;
                if (press.button == kTouchPad && out->touch == kNoTouch && out->fingers == 0) {
                    // Supply the contact reported by the normal left touchpad action.
                    out->touch = kTouchLeft;
                }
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
    if (const u32 at = Config::Get().notice_at; at != 0) { // test runs: a notice at that second, to see where it sits
        static std::atomic<bool> shown{false};
        if (Log::Milliseconds() / 1000 >= at && !shown.exchange(true)) {
            Notice::Show(L"Controller motion sensor: ON\nHold A = sideways, hold X = shake, right stick = aim\n"
                         L"(L3 + R3 turns it off)", 6000);
        }
    }
    MouseCamera::SetFactor(SpeedFactor((out->buttons & kL2) != 0 ? 1 : 0));
    NoteRecent(*out);
}

} // namespace Host::Gamepad
