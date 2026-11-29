// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <array>
#include <string>

#include "base/types.h"

// What the player does with their hands, in the PS4 controller's terms: a DualSense (read
// directly, host/dualsense.h), the first Xbox-style controller Windows knows (XInput), and the
// keyboard and mouse while the program's window has the focus. All count at once.
//
// The keyboard and the mouse buttons go through a table of bindings (Bindings, below). It starts
// as the owner's layout of the legacy build (20/11/2026): W A S D = left stick, I J K L =
// right stick, Space = cross, left Shift = circle, C = square, F = triangle, Q / E = L1 / R1,
// U / O = L3 / R3, Enter (or Esc, or M) = options, arrow keys = d-pad, numpad 8 / 6 / 2 / 4 =
// triangle / circle / cross / square, R / G = a finger pressing the touch pad's left / right half,
// Tab = its middle, T held = a finger resting on the touch pad (no press) that the mouse moves.
// The spray can (the owner's request, 21/11/2026): Z held = the controller sideways, X held =
// shaking it, both = shaking it sideways; the mouse aims the pose while Z or X is held. Mouse (a
// click in the window takes it, Alt gives it back): movement turns the game's camera directly
// while playing (host/mouse_camera.h; in menus and scenes, and with mouse_camera=0, it tilts the
// right stick: in menus and scenes only sideways), left button = R2, right button = L2; - and =
// make it slower or faster. The wheel (owner, 21/11/2026), in menus and scenes and with or without
// the click: a notch pushes the right stick up (forward) or down for a moment, which zooms the
// pause menu's map; while playing it does nothing. The mouse's movement, its wheel and - / = are
// not in the table yet.
namespace Host::Gamepad {

enum Touch : u8 { kNoTouch = 0, kTouchLeft = 1, kTouchRight = 2, kTouchMiddle = 3 };

struct State {
    u32 buttons = 0; // the PS4's bits (libs/pad.cpp)
    u8 left_x = 0x80, left_y = 0x80, right_x = 0x80, right_y = 0x80;
    u8 l2 = 0, r2 = 0;
    u8 touch = kNoTouch; // a finger pressing the touch pad (with its click), and where
    // The motion sensor, with the frame, units and meaning of Host::DualSense::Reading: a Sony
    // controller's own, or a pose made from keys and sticks (held sideways, aimed: the spray can).
    // At rest: lying flat and still.
    float orientation[4] = {0.0f, 0.0f, 0.0f, 1.0f};
    float acceleration[3] = {0.0f, 9.81f, 0.0f};
    float angular_velocity[3] = {};
    // Fingers on the touch pad of a Sony controller (up to two): where, on the DualShock 4's grid the PS4 hands the game
    // (0..1919 across, 0..942 down), and the controller's number for each touch (a new one each time
    // a finger comes down: a swipe is the same number moving).
    struct Finger {
        u16 x = 0, y = 0;
        u8 id = 0;
    };
    u8 fingers = 0;
    Finger finger[2];
};

void Read(State* out);
// The last changes of what Read gave the game (buttons, sticks, triggers, fingers on the touch
// pad), one line each with its time in the run, for the moment report (F8).
std::string RecentInput();
// The game's two rumble motors (0 = off .. 0xFF): `large` the strong low one, `small` the light
// high one; to a Sony controller and to an Xbox-style controller, whichever is there.
void Rumble(u8 large, u8 small);

// While the port asks the player something in a window of its own (a system dialog of the PS4),
// the game sees the controller at rest, as on the PS4; it gets it back once every button and
// trigger is let go after the question ends (the press that answered does not reach the game).
// Calls nest (the controls window open during a system dialog): the game gets it back after the
// last one ends.
void HeldBySystem(bool held);
// For a read of the game's: whether it gets `now` or the controller at rest.
bool AtRestForGame(const State& now);

// Whether the keyboard and mouse were used last (a key Read maps, or a mouse button while the window
// holds the mouse) rather than a controller (a button, or a stick or trigger past half way). It
// starts as the controller; the test inputs (pad_* settings) do not count. The texture cache shows
// keyboard and mouse pictures over the game's button glyphs while it is true (button_icons).
bool KeyboardMouseLast();
// The hands used last, for the pictures of the controls: the keyboard and mouse, a Sony controller
// (the game's own pictures; a Switch-mode controller comes through the same reader and counts as
// one), or an Xbox-style controller (XInput). Decided by which device a press started on.
enum class Family : u8 { kKeyboardMouse, kSony, kXbox };
Family IconFamily();
// The renderer saw the game draw its OPTIONS page (the controller picture's programs) this frame:
// the pause menu's F1 hint shows only while that page is on the screen. Any thread.
void NoteOptionsPageDrawn();
// The renderer drew one of the spray can's prompt pictures (gpu/textures.cpp): `motion` for the
// "hold it sideways" hand or the "shake" strip, else an "R2" block. While the painting is on the
// screen, the mouse aims the can without a key held and a hint names the keys. Any thread.
void NoteSprayPrompt(bool motion);

// ---- Bindings: the keys and mouse buttons that stand for each PS4 control ----
// Read() reads the keyboard and the mouse buttons through this table. A control may have several
// bindings (Space and numpad 2 are both cross); the first one is the one its icon shows
// (IconName). The controls window (host/controls_window.h, F1) changes them; they are kept in
// <user_dir>\controls.ini (SaveBindings) and read back from it the first time they are used.
enum class Control : u8 {
    kCross, kCircle, kSquare, kTriangle, kL1, kR1, kL2, kR2, kL3, kR3, kOptions,
    kUp, kRight, kDown, kLeft, // the d-pad's directions, each on its own
    kDpad,                     // the whole d-pad: four keys (Input::kKeys)
    kLeftStick, kRightStick,   // four keys, or (the right one) the mouse's movement
    kTouchPad,                 // a finger pressing the touch pad in its middle
    kTouchPadLeft,             // ... on its left half
    kTouchPadRight,            // ... on its right half (both halves held: two fingers)
    kSideways, kShake,         // the motion sensor without one: the controller held sideways, shaken
    kFinger,                   // a finger resting on the touch pad (no press), moved by the mouse
    kCount
};
inline constexpr u32 kControls = static_cast<u32>(Control::kCount);

enum class Input : u8 {
    kNone,
    kKey,         // code[0]: a Windows virtual-key code
    kMouseButton, // code[0]: a MouseButton
    kKeys,        // code[0..3]: the virtual keys for up, left, down and right (the d-pad or a stick)
    kMouseMove,   // the mouse's movement (the right stick: the camera)
};

// The mouse's buttons, by the bit Window::TakeMouse reports each on (the wheel's notches are not
// buttons there).
enum MouseButton : u8 { kMouseLeft, kMouseRight, kMouseMiddle, kMouse4, kMouse5, kMouseWheelUp, kMouseWheelDown };

struct Binding {
    Input input = Input::kNone;
    u8 code[4] = {};
};

inline constexpr u32 kMostBindings = 4; // per control
using Bindings = std::array<std::array<Binding, kMostBindings>, kControls>; // by Control, kNone ends a list

// The owner's layout of the legacy build (above): the bindings in use when none were saved.
Bindings DefaultBindings();
// A copy of the bindings in use (any thread).
Bindings CurrentBindings();
// Speeds the player sets in the controls window (F1), in percent of the port's own, kept in
// <user_dir>\speeds.ini: the mouse turning the camera, the same while aiming (L2 held) and while
// the spray can is aimed, the right stick aiming the spray can, and W A S D (the left stick from
// keys) on the pause menu's map.
struct Speeds {
    u32 mouse = 75, mouse_aim = 50, spray_stick = 40, map_keys = 35;
};
inline constexpr u32 kSpeedLowest = 5, kSpeedHighest = 300;
Speeds CurrentSpeeds();
// Puts them in use at once and writes the file (any thread).
void SetSpeeds(const Speeds& speeds);

// Puts other bindings in use and raises BindingsVersion (any thread).
void SetBindings(const Bindings& bindings);
// A number that goes up each time the bindings change (the texture cache paints the button icons
// again then).
u32 BindingsVersion();
// Keeps `bindings` in <user_dir>\controls.ini for the next start: the port's own memory, not a file
// for the player (a missing or broken one means DefaultBindings). False when it could not be written.
bool SaveBindings(const Bindings& bindings);
// The name of the icon (assets\button-icons) of the first binding of `control` that has one:
// key_<name> for a key, mouse_<name> for a mouse button, move_WASD and move_Arrows for those four
// keys, mouse_move for the mouse's movement. A d-pad direction with no binding of its own falls
// back to its key among the whole d-pad's four. Empty when none has an icon (the game's own glyph
// stays).
std::string IconName(Control control);
// The picture name of a control for the Xbox-style family (assets\button-icons\xbox), or empty.
std::string XboxIconName(Control control);

} // namespace Host::Gamepad
