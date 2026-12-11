// SPDX-License-Identifier: GPL-3.0-or-later
#include "host/input_tape.h"

#include <atomic>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <type_traits>
#include <vector>

#include "base/log.h"
#include "core/runtime.h"
#include "host/mouse_camera.h"

namespace Host::InputTape {
namespace {

constexpr char kChannel[] = "host.tape";
// '2': the bytes between the state's fields are zero and the motion sensor is kept at most 20
// times a second (review of 26/11/2026). '1' has the same layout and is still read.
constexpr char kMagic[8] = {'S', 'S', 'N', 'T', 'A', 'P', 'E', '2'};
constexpr char kMagicOld[8] = {'S', 'S', 'N', 'T', 'A', 'P', 'E', '1'};
constexpr u64 kMotionEveryMs = 50;

// One change: when (milliseconds since the start; `after_camera`: since the camera first ran),
// the mouse's turn since the entry before, and the state from then on.
struct Entry {
    u32 ms = 0;
    u8 after_camera = 0;
    u8 unused[3] = {};
    s32 mouse_dx = 0, mouse_dy = 0;
    Gamepad::State state;
};
static_assert(std::is_trivially_copyable_v<Entry>);
static_assert(offsetof(Gamepad::State, acceleration) == offsetof(Gamepad::State, orientation) + 16 &&
              offsetof(Gamepad::State, angular_velocity) == offsetof(Gamepad::State, orientation) + 28);

// The state's fields into storage that is all zero first: the bytes between the fields never carry
// whatever was on the stack (they went to the file, and made two equal states compare different).
void Clean(Gamepad::State* to, const Gamepad::State& from) {
    std::memset(static_cast<void*>(to), 0, sizeof(*to));
    to->buttons = from.buttons;
    to->left_x = from.left_x;
    to->left_y = from.left_y;
    to->right_x = from.right_x;
    to->right_y = from.right_y;
    to->l2 = from.l2;
    to->r2 = from.r2;
    to->touch = from.touch;
    std::memcpy(to->orientation, from.orientation, sizeof(to->orientation));
    std::memcpy(to->acceleration, from.acceleration, sizeof(to->acceleration));
    std::memcpy(to->angular_velocity, from.angular_velocity, sizeof(to->angular_velocity));
    to->fingers = from.fingers < 2 ? from.fingers : 2; // a damaged tape entry cannot ask for more than there are
    for (int i = 0; i < 2; ++i) {
        to->finger[i].x = from.finger[i].x;
        to->finger[i].y = from.finger[i].y;
        to->finger[i].id = from.finger[i].id;
    }
}

// True when two cleaned states differ in something the hands did (the motion sensor apart: a real
// controller's changes on every read).
bool HandsDiffer(Gamepad::State a, Gamepad::State b) {
    constexpr size_t motion = sizeof(a.orientation) + sizeof(a.acceleration) + sizeof(a.angular_velocity);
    std::memset(static_cast<void*>(a.orientation), 0, motion);
    std::memset(static_cast<void*>(b.orientation), 0, motion);
    return std::memcmp(&a, &b, sizeof(a)) != 0;
}

struct Tape {
    std::mutex lock;
    bool looked = false;
    std::FILE* out = nullptr;        // recording
    std::vector<Entry> entries;      // replaying
    size_t next = 0;
    bool replaying = false;
    Gamepad::State last;             // the state in force
    u64 camera_ms = 0;               // when the game's camera first ran in this run (0: not yet)
    u64 flushed_ms = 0;
    u64 written_ms = 0;
    bool last_clean = false; // `last` went through Clean (recording)
};

Tape& GetTape() {
    static Tape tape;
    return tape;
}
} // namespace

u64 CameraMs() {
    Tape& t = GetTape();
    std::lock_guard guard(t.lock);
    return t.camera_ms;
}

namespace {

std::atomic<s32> g_mouse_dx{0}, g_mouse_dy{0};
std::atomic<bool> g_replaying{false};

void Open(Tape& t) {
    t.looked = true;
    const Config::Settings& c = Config::Get();
    if (!c.input_replay.empty()) {
        if (std::FILE* in = _wfopen(c.input_replay.c_str(), L"rb")) {
            char magic[8] = {};
            u32 size = 0;
            if (std::fread(magic, 1, 8, in) == 8 &&
                (std::memcmp(magic, kMagic, 8) == 0 || std::memcmp(magic, kMagicOld, 8) == 0) &&
                std::fread(&size, 4, 1, in) == 1 && size == sizeof(Entry)) {
                Entry entry;
                while (std::fread(&entry, sizeof(entry), 1, in) == 1) {
                    t.entries.push_back(entry);
                }
            }
            std::fclose(in);
        }
        t.replaying = !t.entries.empty();
        g_replaying.store(t.replaying);
        if (t.replaying) {
            LOG_INFO(kChannel, "replaying %zu changes of input from %ls (the hands are ignored)", t.entries.size(),
                     c.input_replay.c_str());
        } else {
            LOG_WARN(kChannel, "%ls is not an input recording of this build: nothing is replayed", c.input_replay.c_str());
        }
        return;
    }
    if (!c.input_record.empty()) {
        t.out = _wfopen(c.input_record.c_str(), L"wb");
        if (t.out != nullptr) {
            const u32 size = sizeof(Entry);
            std::fwrite(kMagic, 1, 8, t.out);
            std::fwrite(&size, 4, 1, t.out);
            LOG_INFO(kChannel, "the input is recorded in %ls", c.input_record.c_str());
        } else {
            LOG_WARN(kChannel, "%ls could not be made: the input is not recorded", c.input_record.c_str());
        }
    }
}

} // namespace

bool Replaying() {
    return g_replaying.load(std::memory_order_relaxed);
}

void NoteMouse(s32 dx, s32 dy) {
    g_mouse_dx.fetch_add(dx, std::memory_order_relaxed);
    g_mouse_dy.fetch_add(dy, std::memory_order_relaxed);
}

void Pass(Gamepad::State* state) {
    Tape& t = GetTape();
    std::lock_guard guard(t.lock);
    if (!t.looked) {
        Open(t);
    }
    if (t.out == nullptr && !t.replaying) {
        return;
    }
    const u64 now = Log::Milliseconds();
    if (t.camera_ms == 0 && MouseCamera::Active()) {
        t.camera_ms = now;
        LOG_INFO(kChannel, "the game's camera first ran at %llu ms: the input's times count from here", now);
    }
    const bool after = t.camera_ms != 0;
    const u32 at = static_cast<u32>(after ? now - t.camera_ms : now);
    if (t.replaying) {
        // Every entry whose time has come: its state is in force from now, its mouse turn is made.
        while (t.next < t.entries.size()) {
            const Entry& e = t.entries[t.next];
            const bool due = e.after_camera != 0 ? after && at >= e.ms : !after && at >= e.ms;
            // The recording's part from before its camera ran is dropped once this run's camera runs.
            const bool stale = e.after_camera == 0 && after;
            if (!due && !stale) {
                break;
            }
            if (due) {
                t.last = e.state;
                if (e.mouse_dx != 0 || e.mouse_dy != 0) {
                    MouseCamera::AddMotion(e.mouse_dx, e.mouse_dy);
                }
            }
            if (++t.next == t.entries.size()) {
                if (Config::Get().input_replay_then_live) { // tests: the hands from here (and pad_* inputs)
                    LOG_INFO(kChannel, "the replay reached its end at %llu ms: the hands from here", now);
                    t.replaying = false;
                    g_replaying.store(false);
                    return;
                }
                LOG_INFO(kChannel, "the replay reached its end at %llu ms: the controller is at rest from here", now);
                t.last = Gamepad::State{};
            }
        }
        *state = t.last;
        return;
    }
    const s32 dx = g_mouse_dx.exchange(0, std::memory_order_relaxed), dy = g_mouse_dy.exchange(0, std::memory_order_relaxed);
    // A change of the hands at once; the motion sensor alone at most 20 times a second (a real
    // controller's changes on every read: each read was an entry and a write, on the game's
    // thread); and a second gone by (so that the recording's end is known to within a second: a
    // replay rests the controller after the last entry).
    Gamepad::State clean;
    Clean(&clean, *state);
    if (!t.last_clean) {
        Gamepad::State rest;
        Clean(&rest, Gamepad::State{});
        std::memcpy(static_cast<void*>(&t.last), &rest, sizeof(rest));
        t.last_clean = true;
    }
    const u64 since = now - t.written_ms;
    const bool hands = dx != 0 || dy != 0 || HandsDiffer(t.last, clean);
    const bool motion = since >= kMotionEveryMs && std::memcmp(&t.last, &clean, sizeof(clean)) != 0;
    if (!hands && !motion && since < 1000) {
        return;
    }
    t.written_ms = now;
    Entry entry;
    std::memset(static_cast<void*>(&entry), 0, sizeof(entry));
    entry.ms = at;
    entry.after_camera = after ? 1 : 0;
    entry.mouse_dx = dx;
    entry.mouse_dy = dy;
    std::memcpy(static_cast<void*>(&entry.state), &clean, sizeof(clean));
    std::memcpy(static_cast<void*>(&t.last), &clean, sizeof(clean));
    std::fwrite(&entry, sizeof(entry), 1, t.out);
    if (now - t.flushed_ms >= 1000) { // on the disk every second: a crash keeps all but the last second
        std::fflush(t.out);
        t.flushed_ms = now;
    }
}

} // namespace Host::InputTape
