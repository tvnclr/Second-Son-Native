// SPDX-License-Identifier: GPL-3.0-or-later
#include "host/input_tape.h"

#include <atomic>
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
constexpr char kMagic[8] = {'S', 'S', 'N', 'T', 'A', 'P', 'E', '1'};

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
};

Tape& GetTape() {
    static Tape tape;
    return tape;
}

std::atomic<s32> g_mouse_dx{0}, g_mouse_dy{0};
std::atomic<bool> g_replaying{false};

void Open(Tape& t) {
    t.looked = true;
    const Config::Settings& c = Config::Get();
    if (!c.input_replay.empty()) {
        if (std::FILE* in = _wfopen(c.input_replay.c_str(), L"rb")) {
            char magic[8] = {};
            u32 size = 0;
            if (std::fread(magic, 1, 8, in) == 8 && std::memcmp(magic, kMagic, 8) == 0 &&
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
                LOG_INFO(kChannel, "the replay reached its end at %llu ms: the controller is at rest from here", now);
                t.last = Gamepad::State{};
            }
        }
        *state = t.last;
        return;
    }
    const s32 dx = g_mouse_dx.exchange(0, std::memory_order_relaxed), dy = g_mouse_dy.exchange(0, std::memory_order_relaxed);
    // A change, or a second gone by (so that the recording's end is known to within a second: a
    // replay rests the controller after the last entry).
    static u64 written_ms = 0;
    if (dx == 0 && dy == 0 && std::memcmp(&t.last, state, sizeof(*state)) == 0 && now - written_ms < 1000) {
        return;
    }
    written_ms = now;
    Entry entry;
    entry.ms = at;
    entry.after_camera = after ? 1 : 0;
    entry.mouse_dx = dx;
    entry.mouse_dy = dy;
    std::memcpy(&entry.state, state, sizeof(*state));
    std::memcpy(&t.last, state, sizeof(*state));
    std::fwrite(&entry, sizeof(entry), 1, t.out);
    if (now - t.flushed_ms >= 1000) { // on the disk every second: a crash keeps all but the last second
        std::fflush(t.out);
        t.flushed_ms = now;
    }
}

} // namespace Host::InputTape
