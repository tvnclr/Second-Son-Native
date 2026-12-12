// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/debug_moment.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cwchar>
#include <cstring>
#include <deque>
#include <filesystem>
#include <limits>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <tuple>
#include <vector>

#include <immintrin.h>
#include <windows.h>

#include "base/log.h"
#include "base/sha1.h"
#include "core/addrspace.h"
#include "core/modules.h"
#include "core/runtime.h"
#include "gpu/textures.h"
#include "host/presenter.h"

namespace DebugMoment {
namespace {

constexpr u64 kManager = 0x800E13C40;
constexpr u64 kSelect = 0x8000FD890;
constexpr u64 kHero = 0x807F292B8;
constexpr u64 kGraffitiMinigames = 0x807F292F8;
constexpr u64 kGraffitiProxySites = 0x807F29A08;
constexpr u64 kRenderCamera = 0x807F2D2B8;
constexpr u64 kCameraStack = 0x801D1C3F0;
constexpr u64 kPauseCount = 0x801D1F7FC;
constexpr u64 kForegroundMenu = 0x801D1F800;
constexpr u64 kMovieByte = 0x801D1FB0A;
constexpr u64 kTimeOfDay = 0x807F8E800;
constexpr u64 kWetness = 0x800E87C80;
constexpr u64 kResolveEnvironment = 0x8001BA7C0;
constexpr u64 kActiveMission = 0x807F10DA0;
constexpr u64 kMapIcons = 0x807F8E900;
constexpr u64 kFindPack = 0x800305520;
constexpr u64 kQueueOpen = 0x8001C17B0;
constexpr u64 kRegister = 0x80044F5B0;
constexpr u64 kDetach = 0x80044FC40;
constexpr char kStreamLog[] = "stream.log";

std::atomic<bool> g_installed{false};
std::atomic<bool> g_requested{false};
std::atomic<u32> g_marks{0};
std::optional<float> g_wetness_override;
std::optional<float> g_wetness_resolved;
SRWLOCK g_renderer_lock = SRWLOCK_INIT;
struct RendererState {
    u64 frame = 0;
    size_t pipelines = 0, textures = 0;
};
RendererState g_renderer;

struct Owners {
    std::mutex mutex;
    u64 next = 0;
    // Several live texture objects can reference the same pixel data. In that case the renderer
    // has no ownership proof from the descriptor alone.
    std::map<std::tuple<u64, u32, u32>, std::map<u64, u64>> active;
};

std::atomic<Owners*> g_owners{nullptr};

// The call hooks run on the game's update thread, alongside the slot and pack state writers.
// Read through the OS so missing, decommitted or inaccessible guest pages return unknown.
bool ReadBytes(u64 address, void* out, size_t bytes) {
    if (address < AddrSpace::kImageBase || address >= AddrSpace::kArenaBase + AddrSpace::kArenaSize ||
        bytes > AddrSpace::kArenaBase + AddrSpace::kArenaSize - address) {
        return false;
    }
    return ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<const void*>(address), out, bytes, nullptr);
}

template <typename T>
std::optional<T> Read(u64 address) {
    T value{};
    if (ReadBytes(address, &value, sizeof(value))) {
        return value;
    }
    return std::nullopt;
}

std::string ReadName(u64 address) {
    char name[192];
    size_t from = 0;
    while (from < sizeof(name)) {
        const size_t bytes = std::min(sizeof(name) - from, 0x1000ull - ((address + from) & 0xfff));
        if (!ReadBytes(address + from, name + from, bytes)) {
            break;
        }
        const char* end = static_cast<const char*>(std::memchr(name + from, 0, bytes));
        if (end) {
            if (end != name && std::all_of(static_cast<const char*>(name), end, [](unsigned char c) {
                    return c >= 32 && c < 127 && c != '"';
                })) {
                return std::string(name, end - name);
            }
            break;
        }
        from += bytes;
    }
    return "unknown";
}

std::string PackName(u64 pack) {
    const auto name = Read<u64>(pack + 0x70);
    return name && *name ? ReadName(*name + 2) : "unknown";
}

template <typename T>
std::string Value(const std::optional<T>& value) {
    return value ? std::to_string(*value) : "unknown";
}

std::string Pointer(const std::optional<u64>& value) {
    if (!value || *value == 0) {
        return "unknown";
    }
    char text[24];
    std::snprintf(text, sizeof(text), "%#llx", *value);
    return text;
}

std::string RegistryHead(const std::optional<u64>& head) {
    return head == 0 ? "none" : Pointer(head);
}

using Point = std::array<float, 4>;
using Transform = std::array<Point, 4>;
using ActorMatrix = Transform*(PS4_ABI*)(Transform*, u64);
using SetActorVector = void(PS4_ABI*)(u64, __m128);
using SetActorMatrix = void(PS4_ABI*)(u64, const Transform*);

constexpr u64 kActorMatrix = 0x8005AB1F0;
constexpr u64 kSetActorPosition = 0x8005AC180;
constexpr u64 kSetActorOrientation = 0x8005AB530;
constexpr u64 kSetViewTarget = 0x8005AC6A0;
constexpr u64 kSetCameraTransform = 0x800581A80;
constexpr u64 kResetCameraHistory = 0x800584370;

bool Finite(const Point& point) {
    return std::all_of(point.begin(), point.end(), [](float value) { return std::isfinite(value); });
}

std::optional<Point> ReadPoint(u64 address) {
    const auto point = Read<Point>(address);
    return point && Finite(*point) ? point : std::nullopt;
}

// Same world-space conversion as the actor's getter, with guarded reads for a mark taken
// during a scene change. A null parent means +0x120 is already world space.
std::optional<Point> ReadActorPosition(u64 actor) {
    const auto position = ReadPoint(actor + 0x120);
    const auto parent = Read<u64>(actor + 0x38);
    const auto uses_parent = Read<u8>(actor + 0xf0);
    if (!position || !parent || !uses_parent) {
        return std::nullopt;
    }
    if (!*parent || !*uses_parent) {
        return position;
    }
    const auto index = Read<s32>(actor + 0xec);
    const auto matrices = Read<u64>(*parent + 0x288);
    if (!index || *index < -1 || !matrices || !*matrices) {
        return std::nullopt;
    }
    const auto transform = Read<Transform>(*matrices + 0x40 + 0x40ll * *index);
    if (!transform) {
        return std::nullopt;
    }
    Point world{};
    for (size_t i = 0; i < world.size(); ++i) {
        world[i] = (*position)[0] * (*transform)[0][i] + (*position)[1] * (*transform)[1][i] +
                   (*position)[2] * (*transform)[2][i] + (*transform)[3][i];
    }
    return Finite(world) ? std::optional{world} : std::nullopt;
}

void PrintPoint(FILE* out, const char* key, const std::optional<Point>& point) {
    if (point) {
        std::fprintf(out, "%s=%.9g %.9g %.9g\n", key, (*point)[0], (*point)[1], (*point)[2]);
    } else {
        std::fprintf(out, "%s=unknown\n", key);
    }
}

void WritePose(FILE* out, u64 hero, u64 camera) {
    PrintPoint(out, "hero_position", ReadActorPosition(hero));
    std::fprintf(out, "hero_parent=%s\nhero_uses_parent=%s\n",
                 Pointer(Read<u64>(hero + 0x38)).c_str(), Value(Read<u8>(hero + 0xf0)).c_str());
    const auto facing = ReadPoint(hero + 0x160);
    if (facing && std::hypot((*facing)[0], (*facing)[1]) > 0.01f) {
        std::fprintf(out, "hero_yaw_degrees=%.9g\n",
                     std::atan2((*facing)[1], (*facing)[0]) * (180.0f / 3.14159265358979323846f));
    } else {
        std::fprintf(out, "hero_yaw_degrees=unknown\n");
    }
    PrintPoint(out, "camera_position", ReadPoint(camera + 0x130));
    PrintPoint(out, "camera_forward", ReadPoint(camera + 0x100));
    PrintPoint(out, "camera_up", ReadPoint(camera + 0x120));
    std::fprintf(out, "camera_near=%s\ncamera_far=%s\ncamera_vertical_fov=%s\n",
                 Value(Read<float>(camera + 0x584)).c_str(), Value(Read<float>(camera + 0x588)).c_str(),
                 Value(Read<float>(camera + 0x598)).c_str());
}

void WriteWorldState(FILE* out, bool supported) {
    // The game exposes the authored clock through 0x8000E3210. CLOCK_TIME converts
    // the same day fraction to hours and minutes. The selected preset has its own key.
    const auto time = supported ? Read<float>(kTimeOfDay + 0x28) : std::nullopt;
    if (time && *time >= 0.0f && *time <= 1.0f) {
        const int minutes = static_cast<int>(std::lround(*time * 1440.f)) % 1440;
        std::fprintf(out, "time_of_day=%02d:%02d\n", minutes / 60, minutes % 60);
    } else {
        std::fprintf(out, "time_of_day=unknown\n");
    }
    const u64 preset = supported ? Read<u64>(kTimeOfDay).value_or(0) : 0;
    const u64 preset_data = Read<u64>(preset + 0x28).value_or(0);
    std::fprintf(out, "time_of_day_preset=%s\n", ReadName(Read<u64>(preset_data + 0x58).value_or(0)).c_str());
    // The wetness getters fall back to the local preset at manager +0x08.
    const u64 environment = preset ? preset : (supported ? Read<u64>(kTimeOfDay + 0x08).value_or(0) : 0);
    const auto authored = [environment](u64 offset) {
        return environment ? Read<float>(environment + offset) : std::nullopt;
    };
    auto request = supported ? Read<u64>(kTimeOfDay + 0x10) : std::nullopt;
    if (request == ~0ull) {
        request.reset();
    }
    std::fprintf(out, "weather_kind=%s\nweather_params=%s\nweather_requested_key=%s\n"
                      "wetness_authored=%s\nwetness_puddle_level=%s\nwetness_wall_multiplier=%s\n"
                      "wetness_streak_level=%s\nwetness_ripple_rate=%s\nwetness_effective=%s\n"
                      "wetness_override=%s\nwetness_before_override=%s\n",
                 Value(environment ? Read<s32>(environment + 0x3d8) : std::nullopt).c_str(),
                 Pointer(environment).c_str(), Pointer(request).c_str(),
                 Value(authored(0x348)).c_str(), Value(authored(0x350)).c_str(), Value(authored(0x34c)).c_str(),
                 Value(authored(0x354)).c_str(), Value(authored(0x358)).c_str(),
                 Value(supported ? Read<float>(kWetness) : std::nullopt).c_str(),
                 Value(supported ? g_wetness_override : std::nullopt).c_str(),
                 Value(supported ? g_wetness_resolved : std::nullopt).c_str());

    // 0x8004FD010 records the current mission. The mission update reads the state
    // and substate at +0x11c and +0x120, and CURRENT_CHECKPOINT caches a key at +0x140.
    const u64 mission = supported ? Read<u64>(kActiveMission).value_or(0) : 0;
    const u64 mission_data = Read<u64>(mission + 0x28).value_or(0);
    auto checkpoint = Read<u64>(mission + 0x140);
    if (checkpoint == ~0ull) {
        checkpoint.reset();
    }
    std::fprintf(out, "mission=%s\nmission_key=%s\nmission_state=%s\nmission_step=%s\nmission_checkpoint=%s\n",
                 ReadName(Read<u64>(mission_data + 0x58).value_or(0)).c_str(),
                 Pointer(Read<u64>(mission_data + 0x18)).c_str(), Value(Read<s32>(mission + 0x11c)).c_str(),
                 Value(Read<s32>(mission + 0x120)).c_str(), Pointer(checkpoint).c_str());
}

void WriteMapIcons(FILE* out) {
    wchar_t obelisk_option[2]{};
    const bool obelisk_report =
        GetEnvironmentVariableW(L"SSN_TEST_OBELISK", obelisk_option, 2) == 1 && obelisk_option[0] == L'1';
    auto set = Read<u64>(kMapIcons + 0x20);
    std::fprintf(out, "map_icon_head=%s user_waypoint_id=%s\n", RegistryHead(set).c_str(),
                 Value(Read<s32>(kMapIcons + 0xc8)).c_str());
    constexpr s32 kMaxRows = 2048;
    s32 remaining = kMaxRows;
    for (u32 i = 0; i < 16 && set.value_or(0) != 0 && remaining > 0; ++i) {
        const u64 data = Read<u64>(*set + 0x28).value_or(0);
        const u64 rows = Read<u64>(*set + 0x130).value_or(0);
        const auto count = Read<s32>(*set + 0x138);
        const u64 kinds = Read<u64>(data + 0x178).value_or(0);
        const s32 kind_count = Read<s32>(data + 0x180).value_or(0);
        std::fprintf(out, "map_icon_set[%u]=%s key=%s count=%s\n", i, Pointer(set).c_str(),
                     Pointer(Read<u64>(data + 0x18)).c_str(), Value(count).c_str());
        if (!count || *count < 0 || (*count > 0 && rows == 0)) {
            std::fprintf(out, "map_icon_set[%u]_unreadable=1\n", i);
        } else {
            const s32 shown = std::min(*count, remaining);
            for (s32 j = 0; j < shown; ++j) {
                const u64 row = rows + 0x60ull * j;
                const auto kind = Read<u8>(row + 0x59);
                const auto key = kinds != 0 && kind && *kind < kind_count
                                     ? Read<u64>(kinds + 0x70ull * *kind + 0x38)
                                     : std::nullopt;
                std::fprintf(out, "map_icon[%u,%d] row=%#llx id=%s kind=%s kind_key=%s flags=%s attached=%s ", i, j,
                             row, Value(Read<s32>(row + 0x38)).c_str(), Value(kind).c_str(), Pointer(key).c_str(),
                             Value(Read<u8>(row + 0x58)).c_str(), RegistryHead(Read<u64>(row + 0x18)).c_str());
                PrintPoint(out, "stored_position", ReadPoint(row));
                if (obelisk_report && kind && (*kind == 73 || *kind == 74)) {
                    const u64 attachment = Read<u64>(row + 0x18).value_or(0);
                    if (attachment != 0) {
                        // Keep the raw pointers so the attachment can be matched to the 1.07 class table.
                        const u64 vtable = Read<u64>(attachment).value_or(0);
                        const u64 object_data = Read<u64>(attachment + 0x28).value_or(0);
                        std::fprintf(out, "  attachment_vtable=%s class_getter=%s attachment_data=%s data_key=%s\n",
                                     Pointer(vtable).c_str(), Pointer(Read<u64>(vtable + 0x28)).c_str(),
                                     Pointer(object_data).c_str(), Pointer(Read<u64>(object_data + 0x18)).c_str());
                    }
                }
            }
            if (shown < *count) {
                std::fprintf(out, "map_icon_set[%u]_truncated=1\n", i);
            }
            remaining -= shown;
        }
        set = Read<u64>(*set + 0x198);
    }
    if (!set || *set != 0) {
        std::fprintf(out, "map_icon_sets_incomplete=1\n");
    }
}

struct Slot {
    std::optional<s32> block, mode, wanted, phase, level, result, target;
    std::optional<u64> pack, request;
    std::string name = "unknown", file = "unknown";
    bool operator==(const Slot&) const = default;
};

struct World {
    u64 blocks = 0;
    u32 count = 0;
};

World ReadWorld() {
    const u64 world = Read<u64>(kManager + 0x30).value_or(0);
    return {Read<u64>(world + 0x2c8).value_or(0), Read<u32>(world + 0x2d0).value_or(0)};
}

Slot ReadSlot(const World& world, bool high, u32 i) {
    Slot slot;
    if (high) {
        struct High {
            s32 state, block;
            u64 pack, request;
        };
        if (const auto data = Read<High>(kManager + 0x1748 + 0x48 * i);
            data && data->state >= 0 && data->state <= 8) {
            slot.mode = data->state;
            if (data->state != 0) {
                slot.block = data->block;
                slot.pack = data->pack;
                slot.request = data->request;
            }
        }
    } else {
        struct Base {
            u64 sequence, request, pack;
            s32 mode, wanted, block;
        };
        if (const auto data = Read<Base>(kManager + 0x14a0 + 0x28 * i);
            data && data->mode >= 0 && data->mode <= 3) {
            slot.mode = data->mode;
            slot.wanted = data->wanted;
            if (data->block >= 0 && static_cast<u32>(data->block) < std::min(world.count, 256u) &&
                Read<s8>(kManager + 0x19b8 + data->block) == static_cast<s8>(i)) {
                slot.block = data->block;
                slot.pack = data->pack;
                slot.request = data->request;
            }
        }
    }
    if (slot.block && *slot.block >= 0 && static_cast<u32>(*slot.block) < std::min(world.count, 256u) &&
        world.blocks != 0) {
        const auto name = Read<u64>(world.blocks + 0x40ull * *slot.block + 0x30);
        slot.name = ReadName(name.value_or(0));
    }
    if (const u64 pack = slot.pack.value_or(0); pack != 0) {
        slot.level = Read<s32>(pack + 0x88);
        slot.phase = Read<s32>(pack + 0xc4);
        if (slot.level || slot.phase) {
            slot.file = PackName(pack);
        } else {
            slot.pack.reset();
        }
    }
    if (const u64 request = slot.request.value_or(0); request != 0) {
        slot.target = Read<s32>(request + 0x70);
        slot.result = Read<s32>(request + 0x74);
        if (!slot.target && !slot.result) {
            slot.request.reset();
        }
    }
    return slot;
}

std::array<Slot, 21> g_slots;
std::atomic<u64> g_update{0};

struct History {
    std::mutex mutex;
    std::deque<std::string> lines;
};

History& Recent() {
    static History history;
    return history;
}

void StreamLine(const char* line) {
    const auto& config = Config::Get();
    if (config.stream_log) {
        LOG_INFO(kStreamLog, "%s", line);
    }
    if (config.moment_report) {
        History& recent = Recent();
        std::scoped_lock lock(recent.mutex);
        recent.lines.emplace_back(line);
        if (recent.lines.size() > 20) {
            recent.lines.pop_front();
        }
    }
}

void FormatSlot(char* line, size_t size, u32 i, const Slot& slot, const Slot& old, u64 us) {
    std::snprintf(line, size,
                  "slot us=%llu frame=%llu kind=%s slot=%u block=\"%s\" index=%s pack=%s file=\"%s\" "
                  "old_block=\"%s\" old_mode=%s mode=%s old_wanted=%s wanted=%s old_phase=%s phase=%s "
                  "level=%s request=%s target=%s result=%s",
                  us, g_update.load(std::memory_order_relaxed), i < 17 ? "base" : "hires",
                  i < 17 ? i : i - 17, slot.name.c_str(),
                  Value(slot.block).c_str(), Pointer(slot.pack).c_str(), slot.file.c_str(), old.name.c_str(),
                  Value(old.mode).c_str(), Value(slot.mode).c_str(), Value(old.wanted).c_str(),
                  Value(slot.wanted).c_str(), Value(old.phase).c_str(), Value(slot.phase).c_str(),
                  Value(slot.level).c_str(), Pointer(slot.request).c_str(), Value(slot.target).c_str(),
                  Value(slot.result).c_str());
}

void WriteReport(u64 us, bool supported) {
    AcquireSRWLockShared(&g_renderer_lock);
    const RendererState renderer = g_renderer;
    ReleaseSRWLockShared(&g_renderer_lock);

    const std::wstring folder = Config::Get().root_dir + L"\\local\\captures";
    std::error_code error;
    std::filesystem::create_directories(folder, error);
    const std::wstring path = folder + L"\\moment-" + std::to_wstring(renderer.frame) + L".txt";
    FILE* out = _wfopen(path.c_str(), L"wb");
    if (out == nullptr) {
        LOG_WARN("moment", "cannot write %ls", path.c_str());
        return;
    }
    const auto menu = supported ? Read<u64>(kForegroundMenu) : std::nullopt;
    const auto menu_data = Read<u64>(menu.value_or(0) + 0x28);
    const auto menu_id = Read<u64>(menu_data.value_or(0) + 0x18);
    const auto hero = supported ? Read<u64>(kHero) : std::nullopt;
    auto graffiti = supported ? Read<u64>(kGraffitiMinigames) : std::nullopt;
    auto proxy = supported ? Read<u64>(kGraffitiProxySites) : std::nullopt;
    const u64 update = g_update.load(std::memory_order_relaxed);
    std::fprintf(out, "frame=%llu game_update=%llu us=%llu\npipelines_pending=%zu textures_pending=%zu\n"
                      "pause_count=%s foreground_menu=%s resource_id=%s movie_byte=%s\n"
                      "hero=%s water_word=%s\ngraffiti_head=%s\n",
                 renderer.frame, update, us, renderer.pipelines, renderer.textures,
                 Value(supported ? Read<s32>(kPauseCount) : std::nullopt).c_str(), Pointer(menu).c_str(),
                 Value(menu_id).c_str(), Value(supported ? Read<u8>(kMovieByte) : std::nullopt).c_str(),
                 Pointer(hero).c_str(),
                 Value(Read<s32>(hero.value_or(0) + 0x1ac4)).c_str(), RegistryHead(graffiti).c_str());
    WritePose(out, hero.value_or(0), supported ? Read<u64>(kRenderCamera).value_or(0) : 0);
    WriteWorldState(out, supported);
    if (supported) {
        WriteMapIcons(out);
    }
    std::fprintf(out, "game_fps=%u\n", Host::Presenter::GameFps());
    for (u32 i = 0; i < 64 && graffiti.value_or(0) != 0; ++i) {
        const u64 entry = *graffiti;
        std::fprintf(out, "graffiti[%u]=%s e4=%s e5=%s\n", i, Pointer(graffiti).c_str(),
                     Value(Read<u8>(entry + 0xe4)).c_str(), Value(Read<u8>(entry + 0xe5)).c_str());
        graffiti = Read<u64>(entry + 0x88);
    }
    if (!graffiti || *graffiti != 0) {
        std::fprintf(out, "graffiti_remainder=unknown\n");
    }
    std::fprintf(out, "graffiti_proxy_head=%s\n", RegistryHead(proxy).c_str());
    for (u32 i = 0; i < 64 && proxy.value_or(0) != 0; ++i) {
        const u64 entry = *proxy;
        const u64 data = Read<u64>(entry + 0x28).value_or(0);
        const u64 name = Read<u64>(data + 0xd0).value_or(0);
        std::fprintf(out, "graffiti_proxy[%u]=%s key=%s pack=\"%s\" kind=%s e4=%s e5=%s\n", i,
                     Pointer(proxy).c_str(), Pointer(Read<u64>(data + 0x18)).c_str(), ReadName(name + 2).c_str(),
                     Value(Read<u32>(data + 0xc0)).c_str(), Value(Read<u8>(entry + 0xe4)).c_str(),
                     Value(Read<u8>(entry + 0xe5)).c_str());
        // The object's own words, to compare a site whose art shows with one whose art does not.
        for (u32 row = 0x90; row < 0x190; row += 0x40) {
            std::fprintf(out, "graffiti_proxy[%u]+%#x=", i, row);
            for (u32 at = row; at < row + 0x40; at += 8) {
                std::fprintf(out, " %016llx", static_cast<unsigned long long>(Read<u64>(entry + at).value_or(~0ull)));
            }
            std::fprintf(out, "\n");
        }
        proxy = Read<u64>(entry + 0x88);
    }
    if (!proxy || *proxy != 0) {
        std::fprintf(out, "graffiti_proxy_remainder=unknown\n");
    }
    for (u32 i = 0; i < g_slots.size(); ++i) {
        char line[1024];
        FormatSlot(line, sizeof(line), i, g_slots[i], {}, us);
        std::fprintf(out, "%s\n", line);
    }
    std::fprintf(out, "\nRecent streaming lines\n");
    {
        History& recent = Recent();
        std::scoped_lock lock(recent.mutex);
        for (const auto& line : recent.lines) {
            std::fprintf(out, "%s\n", line.c_str());
        }
    }
    const bool write_ok = std::ferror(out) == 0;
    const bool closed = std::fclose(out) == 0;
    if (write_ok && closed) {
        LOG_INFO("moment", "report frame=%llu game_update=%llu path=\"%ls\"", renderer.frame, update, path.c_str());
    } else {
        LOG_WARN("moment", "incomplete report at %ls", path.c_str());
    }
}

struct HeroPlacement {
    Point destination{};
    Point source{};
    std::optional<float> yaw;
    std::array<s32, 10> blocks{};
    s32 block_count = 0;
    u64 context = 0;
    u64 world = 0;
    u64 hero = 0;
    u64 next_ground_check = 0;
    bool reported_ground = false;
    bool done = false;
};

HeroPlacement g_placement;

// hero_put, hero_put_at and hero_face give the first placement; hero_put_more adds others,
// "second:x,y,z[:yaw]" separated by ';', taken in order once the one before is done or expired
// (a test that needs two places in one run: destroy something here, then use something there).
struct PlacementRequest {
    u32 at = 0;
    std::wstring put, face;
};
const std::vector<PlacementRequest>& PlacementRequests() {
    static const std::vector<PlacementRequest> requests = [] {
        const auto& config = Config::Get();
        std::vector<PlacementRequest> list;
        if (!config.hero_put.empty()) {
            list.push_back({config.hero_put_at, config.hero_put, config.hero_face});
        }
        size_t at = 0;
        const std::wstring& more = config.hero_put_more;
        while (at < more.size()) {
            size_t end = more.find(L';', at);
            end = end == std::wstring::npos ? more.size() : end;
            const std::wstring entry = more.substr(at, end - at);
            at = end + 1;
            const size_t first = entry.find(L':');
            if (first == std::wstring::npos) {
                continue;
            }
            const size_t second = entry.find(L':', first + 1);
            PlacementRequest request;
            request.at = static_cast<u32>(std::wcstoul(entry.c_str(), nullptr, 10));
            request.put = entry.substr(first + 1, second == std::wstring::npos ? std::wstring::npos : second - first - 1);
            request.face = second == std::wstring::npos ? std::wstring() : entry.substr(second + 1);
            list.push_back(std::move(request));
        }
        return list;
    }();
    return requests;
}
size_t g_placement_index = 0;

bool ParsePlacement(HeroPlacement& placement, const PlacementRequest& request) {
    auto& to = placement.destination;
    wchar_t extra;
    if (std::swscanf(request.put.c_str(), L" %f , %f , %f %lc", &to[0], &to[1], &to[2], &extra) != 3 &&
        std::swscanf(request.put.c_str(), L" %f %f %f %lc", &to[0], &to[1], &to[2], &extra) != 3) {
        return false;
    }
    to[3] = 1.0f;
    // The tile selector packs each rounded grid coordinate into a signed 16-bit cell.
    if (!Finite(to) || std::abs(to[0]) >= 327'000'000.0f || std::abs(to[1]) >= 327'000'000.0f) {
        return false;
    }
    if (!request.face.empty()) {
        float yaw;
        if (std::swscanf(request.face.c_str(), L" %f %lc", &yaw, &extra) != 1 || !std::isfinite(yaw)) {
            return false;
        }
        placement.yaw = std::remainder(yaw, 360.0f) * (3.14159265358979323846f / 180.0f);
    }
    return true;
}

u64 TopTileContext(u64 manager) {
    const u64 list = Read<u64>(manager + 0x40).value_or(0);
    return Read<s32>(manager + 0x48).value_or(0) > 0 ? Read<u64>(list).value_or(0) : 0;
}

bool BeginPreload(u64 manager, HeroPlacement& placement, const Point& origin) {
    // Use the same ranked candidate lookup and context factory as the game's warp. Reserve
    // slots for the source while Delsin is still standing on it.
    const auto nearby = reinterpret_cast<s32(PS4_ABI*)(u64, s32, s32, s32*, __m128)>(0x800100DC0);
    std::array<s32, 2> source{};
    std::array<s32, 3> destination{};
    const s32 sources = nearby(manager, 1, static_cast<s32>(source.size()), source.data(), _mm_loadu_ps(origin.data()));
    const s32 destinations = nearby(manager, 1, static_cast<s32>(destination.size()), destination.data(),
                                    _mm_loadu_ps(placement.destination.data()));
    if (sources <= 0 || sources > static_cast<s32>(source.size()) ||
        destinations <= 0 || destinations > static_cast<s32>(destination.size())) {
        return false;
    }
    const World world = ReadWorld();
    const auto add = [&](s32 block) {
        auto end = placement.blocks.begin() + placement.block_count;
        if (block >= 0 && static_cast<u32>(block) < std::min(world.count, 256u) &&
            std::find(placement.blocks.begin(), end, block) == end) {
            *end = block;
            ++placement.block_count;
        }
    };
    const auto add_with_partner = [&](s32 block) {
        add(block);
        if (block >= 0 && static_cast<u32>(block) < std::min(world.count, 256u)) {
            add(Read<s32>(manager + 0x98 + 0x14ull * block).value_or(-1));
        }
    };
    std::for_each(source.begin(), source.begin() + sources, add_with_partner);
    std::for_each(destination.begin(), destination.begin() + destinations, add_with_partner);
    if (placement.block_count == 0) {
        return false;
    }
    using Begin = u64*(PS4_ABI*)(u64*, u64, s32, const s32*, s32, const s32*, const void*, __m128);
    reinterpret_cast<Begin>(0x800100B00)(&placement.context, manager, placement.block_count, placement.blocks.data(),
                                      0, nullptr, nullptr, _mm_loadu_ps(placement.destination.data()));
    placement.source = origin;
    LOG_INFO("moment", "hero_put: preloading %d base tiles for %g %g %g", placement.block_count,
             placement.destination[0], placement.destination[1], placement.destination[2]);
    return placement.context != 0;
}

void EndPreload(u64 manager, HeroPlacement& placement, bool cancelled) {
    if (placement.context != 0) {
        if (TopTileContext(manager) == placement.context) {
            reinterpret_cast<void(PS4_ABI*)(u64, bool, bool)>(0x800100340)(manager, false, cancelled);
        }
        // The factory returns one reference and the manager owns another while queued.
        const u32 refs = Read<u32>(placement.context + 8).value_or(0);
        if (refs > 0 && --*reinterpret_cast<u32*>(placement.context + 8) == 0) {
            reinterpret_cast<void(PS4_ABI*)(u64)>(0x8000AA250)(placement.context);
        }
        placement.context = 0;
    }
    placement.done = true;
}

std::optional<float> GroundHeight(const Point& destination, float range) {
    // The optional ground snap in the native warp uses these filters. Limit the probe
    // to the height of the recorded floor so a hit far below a roof cannot release it.
    struct alignas(16) GroundFilter {
        Point range;
        u64 accept = 0x8003ACA40, classify = 0x8003ACBF0, data = 0;
    };
    GroundFilter filter{{-range, range, 0.f, 0.f}};
    Point hit{};
    using Probe = bool(PS4_ABI*)(u64, const GroundFilter*, Point*, void*, void*, void*, bool, __m128);
    const bool found = reinterpret_cast<Probe>(0x8003ACCC0)(
        0x807F111E0 + 0x25AD8, &filter, &hit, nullptr, nullptr, nullptr, true, _mm_loadu_ps(destination.data()));
    return found && Finite(hit) ? std::optional{hit[2]} : std::nullopt;
}

void MoveHero(u64 hero, u64 camera, u64 view_target, const HeroPlacement& placement, const Point& origin) {
    alignas(16) Transform hero_transform{};
    alignas(16) Transform view_transform{};
    auto camera_transform = *Read<Transform>(camera + 0x100);
    const auto actor_matrix = reinterpret_cast<ActorMatrix>(kActorMatrix);
    actor_matrix(&hero_transform, hero);
    actor_matrix(&view_transform, view_target);
    for (size_t axis = 0; axis < 3; ++axis) {
        const float delta = placement.destination[axis] - origin[axis];
        camera_transform[3][axis] += delta;
        view_transform[3][axis] += delta;
    }
    hero_transform[3] = placement.destination;
    if (placement.yaw) {
        const float cosine = std::cos(*placement.yaw);
        const float sine = std::sin(*placement.yaw);
        hero_transform[0] = {cosine, sine, 0.0f, 0.0f};
        hero_transform[1] = {-sine, cosine, 0.0f, 0.0f};
        hero_transform[2] = {0.0f, 0.0f, 1.0f, 0.0f};
    }
    const u64 vtable = *Read<u64>(hero);
    const auto vcall = [vtable](u64 offset) { return *Read<u64>(vtable + offset); };
    // The movement and camera part of the warp at 0x80050E6A9–0x80050E7D6.
    reinterpret_cast<void(PS4_ABI*)(u64)>(0x8001F6140)(hero + 0x760);
    reinterpret_cast<void(PS4_ABI*)(u64)>(0x8001F6170)(hero + 0x760);
    reinterpret_cast<SetActorVector>(kSetActorPosition)(hero, _mm_loadu_ps(placement.destination.data()));
    reinterpret_cast<SetActorMatrix>(kSetActorOrientation)(hero, &hero_transform);
    reinterpret_cast<SetActorVector>(vcall(0x130))(hero, _mm_setzero_ps());
    reinterpret_cast<SetActorVector>(vcall(0x138))(hero, _mm_setzero_ps());
    if (reinterpret_cast<bool(PS4_ABI*)(u64)>(0x8002776C0)(hero)) {
        reinterpret_cast<void(PS4_ABI*)(u64)>(vcall(0x120))(hero);
    }
    reinterpret_cast<SetActorMatrix>(kSetViewTarget)(view_target, &view_transform);
    reinterpret_cast<SetActorMatrix>(kSetCameraTransform)(camera, &camera_transform);
    reinterpret_cast<void(PS4_ABI*)(u64, s32, float, float)>(kResetCameraHistory)(camera, 1, 0.f, 0.f);
}

void PutHero(u64 manager, u64 us) {
    const auto& requests = PlacementRequests();
    if (g_placement.done && g_placement_index + 1 < requests.size()) {
        ++g_placement_index; // the next place
        g_placement = HeroPlacement{};
    }
    auto& placement = g_placement;
    if (placement.done || g_placement_index >= requests.size()) {
        return;
    }
    const PlacementRequest& request = requests[g_placement_index];
    const u64 start = 1'000'000ull * request.at;
    if (us < start) {
        return;
    }
    const u64 world = Read<u64>(manager + 0x30).value_or(0);
    const u64 hero = Read<u64>(kHero).value_or(0);
    if (us - start >= 25'000'000 || (placement.context &&
        (world != placement.world || hero != placement.hero || TopTileContext(manager) != placement.context))) {
        LOG_WARN("moment", "hero_put: placement expired or the world changed before a safe landing");
        EndPreload(manager, placement, true);
        return;
    }
    const u64 camera = Read<u64>(kCameraStack + 0x7e0).value_or(0);
    const u64 view_target = Read<u64>(camera + 0x658).value_or(0);
    if (!world || !hero || !view_target || Read<s32>(kPauseCount) != 0 || Read<u8>(kMovieByte) != 0 ||
        Read<u64>(kForegroundMenu) != 0) {
        return;
    }
    if (us < placement.next_ground_check) {
        return;
    }
    placement.next_ground_check = us + 125'000;

    const u64 player = reinterpret_cast<u64(PS4_ABI*)(s32)>(0x8003C73C0)(0);
    const auto origin = ReadActorPosition(hero);
    const u64 vtable = Read<u64>(hero).value_or(0);
    const u64 class_getter = Read<u64>(vtable + 0x28).value_or(0);
    if (player != hero || !origin || !class_getter || reinterpret_cast<s32(PS4_ABI*)(u64)>(class_getter)(hero) != 8 ||
        !Read<Transform>(camera + 0x100)) {
        return;
    }
    if (!placement.context) {
        // A place within 60 m needs no tiles: moved at once, also while the game holds a tile
        // context of its own (on top of the Space Needle the preload below can never begin).
        HeroPlacement near_by;
        if (ParsePlacement(near_by, request) &&
            std::hypot(near_by.destination[0] - (*origin)[0], near_by.destination[1] - (*origin)[1]) < 6000.0f) {
            MoveHero(hero, camera, view_target, near_by, *origin);
            placement.done = true;
            const auto at = ReadActorPosition(hero).value_or(Point{});
            LOG_INFO("moment", "hero_put: moved nearby from %g %g %g to %g %g %g", (*origin)[0], (*origin)[1],
                     (*origin)[2], at[0], at[1], at[2]);
            return;
        }
        if (TopTileContext(manager) != 0) {
            return;
        }
        placement.world = world;
        placement.hero = hero;
        if (!ParsePlacement(placement, request) || !BeginPreload(manager, placement, *origin)) {
            LOG_WARN("moment", "hero_put: expected finite x,y,z and optional yaw, with tiles at both ends");
            EndPreload(manager, placement, true);
        }
        return;
    }
    if (std::hypot((*origin)[0] - placement.source[0], (*origin)[1] - placement.source[1]) > 2000.0f) {
        LOG_WARN("moment", "hero_put: the player moved away while the landing tiles loaded");
        EndPreload(manager, placement, true);
        return;
    }
    for (s32 i = 0; i < placement.block_count; ++i) {
        const s32 block = placement.blocks[i];
        const s8 index = Read<s8>(manager + 0x19b8 + block).value_or(-1);
        const u64 slot = manager + 0x14a0 + 0x28ull * index;
        const u64 pack = Read<u64>(slot + 0x10).value_or(0);
        if (index < 0 || index >= 17 || Read<s32>(slot + 0x20) != block ||
            Read<s32>(slot + 0x18) != 3 || Read<s32>(pack + 0x88) != 4) {
            return;
        }
    }
    const float z = placement.destination[2];
    const auto floor_z = GroundHeight(placement.destination, 200.f);
    if (!floor_z || *floor_z < z - 200.f || *floor_z > z + 25.f) {
        if (!placement.reported_ground) {
            placement.reported_ground = true;
            const auto nearby_floor = floor_z ? floor_z : GroundHeight(placement.destination, 2000.f);
            if (nearby_floor) {
                LOG_INFO("moment", "hero_put: base tiles ready; ground z=%g is outside the landing range of z=%g",
                         *nearby_floor, z);
            } else {
                LOG_INFO("moment", "hero_put: base tiles ready; no landing surface near z=%g", z);
            }
        }
        return;
    }
    MoveHero(hero, camera, view_target, placement, *origin);
    EndPreload(manager, placement, false);
    const auto at = ReadActorPosition(hero).value_or(Point{});
    LOG_INFO("moment", "hero_put: moved from %g %g %g to %g %g %g", (*origin)[0], (*origin)[1], (*origin)[2],
             at[0], at[1], at[2]);
}

PS4_ABI void SelectAndSample(u64 manager) {
    g_update.fetch_add(1, std::memory_order_relaxed);
    reinterpret_cast<void(PS4_ABI*)(u64)>(kSelect)(manager);
    try {
        const u64 us = Log::Microseconds();
        PutHero(manager, us);
        if (!Config::Get().stream_log && !Config::Get().moment_report) {
            return;
        }
        const World world = ReadWorld();
        for (u32 i = 0; i < g_slots.size(); ++i) {
            Slot slot = ReadSlot(world, i >= 17, i >= 17 ? i - 17 : i);
            if (slot == g_slots[i]) {
                continue;
            }
            char line[1024];
            FormatSlot(line, sizeof(line), i, slot, g_slots[i], us);
            StreamLine(line);
            g_slots[i] = std::move(slot);
        }
        if (g_requested.exchange(false, std::memory_order_relaxed)) {
            WriteReport(us, true);
        }
    } catch (...) {
        LOG_WARN(kStreamLog, "could not capture streaming state");
    }
}

// SSN_TEST_ENVIRONMENT="350=1.0,358=4,3d8=i2": floats (or, with i, integers) written into the
// active environment preset at those hex offsets before the game resolves it (tests of the wet
// ground: +0x348 wetness, +0x34c wall multiplier, +0x350 puddle level, +0x354 streaks,
// +0x358 ripple rate, +0x3d8 the weather kind).
struct EnvironmentPoke {
    u32 offset;
    bool integer;
    float f;
    s32 i;
};
std::vector<EnvironmentPoke> g_environment_pokes;
// SSN_TEST_WEATHER=<hex key>: the time-of-day preset asked for at every update (a mark prints the
// key in use as weather_requested_key; blustery, the rain, is 8136092ea1a1ce51).
u64 g_weather_key = 0;

PS4_ABI void ResolveEnvironmentForWetnessTest(u64 manager) {
    if (g_weather_key != 0 && Read<u64>(kTimeOfDay + 0x10)) {
        std::memcpy(reinterpret_cast<void*>(kTimeOfDay + 0x10), &g_weather_key, sizeof(u64));
    }
    if (!g_environment_pokes.empty()) {
        const u64 preset = Read<u64>(kTimeOfDay).value_or(0);
        const u64 environment = preset ? preset : Read<u64>(kTimeOfDay + 0x08).value_or(0);
        if (environment != 0 && Read<float>(environment + 0x3d8)) {
            for (const EnvironmentPoke& poke : g_environment_pokes) {
                if (poke.integer) {
                    std::memcpy(reinterpret_cast<void*>(environment + poke.offset), &poke.i, sizeof(s32));
                } else {
                    std::memcpy(reinterpret_cast<void*>(environment + poke.offset), &poke.f, sizeof(float));
                }
            }
        }
    }
    reinterpret_cast<void(PS4_ABI*)(u64)>(kResolveEnvironment)(manager);
    // The original call just published the resolved wetness. The deferred pass checks
    // this value before drawing. Leave the authored preset and the request alone.
    g_wetness_resolved = Read<float>(kWetness);
    if (g_wetness_resolved && g_wetness_override) {
        std::memcpy(reinterpret_cast<void*>(kWetness), &*g_wetness_override, sizeof(float));
    }
}

PS4_ABI u64 FindTilePack(u64 out, u64 manager, u64 name, u32 kind) {
    const u64 us = Log::Microseconds();
    const u64 result = reinterpret_cast<u64(PS4_ABI*)(u64, u64, u64, u32)>(kFindPack)(out, manager, name, kind);
    try {
        if (const u64 pack = Read<u64>(out).value_or(0); pack != 0) {
            char line[512];
            std::snprintf(line, sizeof(line),
                          "decision us=%llu frame=%llu kind=%s pack=%#llx file=\"%s\" phase=%s",
                          us, g_update.load(std::memory_order_relaxed), kind == 0xd ? "hires" : "base", pack,
                          PackName(pack).c_str(),
                          Value(Read<s32>(pack + 0xc4)).c_str());
            StreamLine(line);
        }
    } catch (...) {
        LOG_WARN(kStreamLog, "could not capture a tile decision");
    }
    return result;
}

PS4_ABI void QueuePackOpen(u64 manager, u64 output, u64 flags, u64 path, u64 attributes) {
    // The original caller passes &pack->file_operation as the output.
    try {
        const u64 pack = output - 0xe8;
        const auto kind = Read<u32>(pack + 0x78);
        if (kind == 4u || kind == 0xdu) {
            char line[768];
            std::snprintf(line, sizeof(line),
                          "open_queued us=%llu frame=%llu kind=%s pack=%#llx file=\"%s\" path=\"%s\"",
                          Log::Microseconds(), g_update.load(std::memory_order_relaxed),
                          kind == 0xdu ? "hires" : "base", pack,
                          PackName(pack).c_str(), ReadName(path).c_str());
            StreamLine(line);
        } else if (kind && Config::Get().stream_log) {
            LOG_INFO(kStreamLog, "open_queued us=%llu frame=%llu kind=%#x pack=%#llx file=\"%s\" path=\"%s\"",
                     Log::Microseconds(), g_update.load(std::memory_order_relaxed), *kind, pack,
                     PackName(pack).c_str(), ReadName(path).c_str());
        }
    } catch (...) {
        LOG_WARN(kStreamLog, "could not capture a queued pack open");
    }
    reinterpret_cast<void(PS4_ABI*)(u64, u64, u64, u64, u64)>(kQueueOpen)(manager, output, flags, path, attributes);
}

void NoteRegistration(bool registering, u64 reference) {
    const auto handle = Read<u64>(reference);
    const u64 texture = Read<u64>(handle.value_or(0)).value_or(0);
    const u64 pack = Read<u64>(texture).value_or(0);
    const auto kind = Read<u32>(pack + 0x78);
    if (kind != 4u && kind != 0xdu) {
        return;
    }
    const auto words = Read<Gcn::TextureWords>(texture + 0x18);
    if (!words) {
        return;
    }
    const auto d = Gpu::Textures::ShapeOf(*words);
    if (d.address == 0) {
        return;
    }
    Owners& owners = *g_owners.load(std::memory_order_acquire);
    std::scoped_lock lock(owners.mutex);
    const auto identity = std::tuple(d.address, d.width, d.height);
    u64 owner = 0;
    if (registering) {
        auto& entries = owners.active[identity];
        if (entries.contains(texture)) {
            return;
        }
        owner = ++owners.next;
        entries.emplace(texture, owner);
    } else {
        const auto entries = owners.active.find(identity);
        if (entries == owners.active.end()) {
            return;
        }
        const auto prior = entries->second.find(texture);
        if (prior == entries->second.end()) {
            return;
        }
        owner = prior->second;
        entries->second.erase(prior);
        if (entries->second.empty()) {
            owners.active.erase(entries);
        }
    }
    LOG_INFO("tex.timeline", "%s us=%llu frame=%llu owner=%llu pack=%#llx file=\"%s\" descriptor=%#llx "
                             "address=%#llx width=%u height=%u format=%u/%u key=%s",
             registering ? "register" : "detach", Log::Microseconds(), g_update.load(std::memory_order_relaxed),
             owner, pack,
             PackName(pack).c_str(), texture + 0x18,
             d.address, d.width, d.height, d.data_format, d.number_format, Pointer(Read<u64>(texture + 0x38)).c_str());
}

PS4_ABI void RegisterTexture(u64 registry, u64 reference) {
    try {
        NoteRegistration(true, reference);
    } catch (...) {
        LOG_WARN("tex.timeline", "could not capture a pack texture registration");
    }
    reinterpret_cast<void(PS4_ABI*)(u64, u64)>(kRegister)(registry, reference);
}

PS4_ABI void DetachTexture(u64 registry, u64 reference) {
    try {
        NoteRegistration(false, reference);
    } catch (...) {
        LOG_WARN("tex.timeline", "could not capture a pack texture detach");
    }
    reinterpret_cast<void(PS4_ABI*)(u64, u64)>(kDetach)(registry, reference);
}

constexpr u64 kClothStep = 0x80012AF90;
constexpr u64 kGuestClock = 0x800E16290;
constexpr u64 kGuestUpdate = 0x801D20384;
constexpr size_t kClothTraceParticles = 512;
using ClothPoint = std::array<float, 4>;
struct ClothMotionSample {
    u64 time_us, state, data, job_asset;
    u32 update, count;
    float step;
    u32 solve_count;
    ClothPoint root;
    std::array<u8, 48> first_particle;
    float solver_step, raw_step;
    u32 reset, fixed;
    std::array<ClothPoint, kClothTraceParticles> target, result;
};
static_assert(sizeof(ClothMotionSample) == 128 + 32 * kClothTraceParticles);
std::mutex g_cloth_motion_lock;
std::vector<ClothMotionSample> g_cloth_motion;
thread_local ClothMotionSample* g_cloth_sample = nullptr;
thread_local bool g_cloth_sample_ready = false;

void SaveClothMotion() {
    const auto path = std::filesystem::path(Config::Get().user_dir) / L"cloth-motion.bin";
    if (auto* file = _wfopen(path.c_str(), L"wb")) {
        std::lock_guard lock(g_cloth_motion_lock);
        constexpr char kHeader[] = "SSNCLOT2";
        std::fwrite(kHeader, 1, sizeof(kHeader) - 1, file);
        const auto written = std::fwrite(g_cloth_motion.data(), sizeof(ClothMotionSample), g_cloth_motion.size(), file);
        const int close = std::fclose(file);
        LOG_INFO("cloth.probe", "wrote %zu of %zu particle samples (close %d)", written, g_cloth_motion.size(), close);
    } else {
        LOG_WARN("cloth.probe", "could not open cloth-motion.bin");
    }
}

// The animation job calls this step with the saved delta in xmm0, once per cloth record.
PS4_ABI void TraceClothStep(u64 state, u64 data, u64 job, u64 inputs, u64 output, float dt) {
    const u32 probe_dt_us = Config::Get().cloth_step_probe_dt_us;
    const float step = probe_dt_us && dt > 0.0f && dt < 0.05f ? static_cast<float>(probe_dt_us) * 1e-6f : dt;
    const u64 us = Log::Microseconds();
    const u64 begin = static_cast<u64>(Config::Get().cloth_step_log_at) * 1'000'000;
    if (us >= begin && us - begin < 5'000'000) {
        const float raw = Read<float>(kGuestClock).value_or(-1.0f);
        const auto update = Read<u32>(kGuestUpdate).value_or(0);
        const s32 count = Read<s32>(data + 0x18).value_or(0);
        const u8 reset = Read<u8>(state + 0x34).value_or(0);
        LOG_INFO("cloth.probe",
                 "us=%llu update=%u state=%#llx data=%#llx particles=%d "
                 "dt=%.9f previous=%.9f raw=%.9f sim=%.9f alternate=%.9f "
                 "input=%.9f "
                 "iterations=%d override=%d link_groups=%d reset=%d",
                 us, update, state, data, count, step, Read<float>(state + 0x30).value_or(-1.0f),
                 raw, Read<float>(kGuestClock + 0x08).value_or(-1.0f),
                 Read<float>(kGuestClock + 0x28).value_or(-1.0f), dt, Read<s32>(data + 0x08).value_or(-1),
                 Read<s32>(state + 0x3c).value_or(-1), Read<s32>(data + 0x28).value_or(-1), reset);
        thread_local ClothMotionSample sample{};
        if (count > 0 && count <= static_cast<s32>(kClothTraceParticles)) {
            sample.time_us = us;
            sample.state = state;
            sample.data = data;
            std::memcpy(&sample.job_asset, reinterpret_cast<const void*>(job + 0x48), sizeof(u64));
            sample.update = update;
            sample.count = static_cast<u32>(count);
            sample.step = step;
            sample.solve_count = 0;
            sample.raw_step = raw;
            sample.reset = reset;
            sample.fixed = 0;
            std::memcpy(&sample.root, reinterpret_cast<const void*>(job + 0x30), sizeof(ClothPoint));
            sample.first_particle.fill(0);
            ReadBytes(Read<u64>(data + 0x10).value_or(0), sample.first_particle.data(), sample.first_particle.size());
            g_cloth_sample = &sample;
            g_cloth_sample_ready = false;
        }
    }
    reinterpret_cast<void(PS4_ABI*)(u64, u64, u64, u64, u64, float)>(kClothStep)(
        state, data, job, inputs, output, step);
    if (auto* sample = g_cloth_sample) {
        g_cloth_sample = nullptr;
        if (g_cloth_sample_ready) {
            std::lock_guard lock(g_cloth_motion_lock);
            if (g_cloth_motion.size() < g_cloth_motion.capacity()) {
                g_cloth_motion.push_back(*sample);
            }
        }
    }
}

// The ferry script polls a Sprig method that counts the cells whose fill is 1.0.
constexpr u64 kFindScriptMethod = 0x8004CF4A0;
constexpr u64 kQueueSprayStamp = 0x8004E6570;
constexpr u64 kStencilCoverage = 0x7DB08F4214AB68B7;
constexpr u64 kStencilPrepareLayer = 0xB143E26EF87DDB90;
constexpr u64 kStencilFinishLayer = 0xCD861F75EBA01A5D;
constexpr s32 kStencilCoverageSlot = 0x48;
constexpr size_t kStencilMethodSize = 0xE8;
constexpr size_t kStencilCallerOffset = 0x602C;
constexpr size_t kStencilCellBranch = 0x78;
constexpr Sha1::Digest kStencilMethodHash{
    0x38, 0x65, 0xdb, 0x7f, 0xdc, 0x86, 0x97, 0x1d, 0x0f, 0xae,
    0xaa, 0x18, 0xc8, 0x34, 0x40, 0x8c, 0xe2, 0xc1, 0x0e, 0x27};
constexpr Sha1::Digest kStencilCallerHash{
    0x44, 0x73, 0x97, 0x3b, 0x3e, 0x68, 0x64, 0x0c, 0x94, 0x89,
    0x1d, 0x1c, 0x71, 0x59, 0xbe, 0x01, 0x40, 0x02, 0xd3, 0xe5};

struct StencilTest {
    u64 method_table = 0;
    u64 first_stamp_ms = 0;
    u32 layer = 0;
    u32 stamps = 0;
    bool pending = false;
    bool forced = false;
    bool warned = false;
    u8 saved_branch = 0;
    // Sprig aligns some operands to eight bytes. The checked method starts at 4 mod 8.
    alignas(8) std::array<u8, kStencilMethodSize + 4> bytecode{};
    u64 method = 0;
    struct MethodDefinition {
        u64 unused[9]{};
        u64 table = 0;
    };
    static_assert(offsetof(MethodDefinition, table) == 0x48);
    MethodDefinition definition;
};

thread_local StencilTest g_stencil_test;

bool PrepareStencilCoverage(StencilTest& test, u64 method_table) {
    const u64 original = Read<u64>(method_table + kStencilCoverageSlot).value_or(0);
    const auto method = Read<std::array<u8, kStencilMethodSize>>(original);
    const auto caller = Read<std::array<u8, 0x34>>(original + kStencilCallerOffset);
    if ((original & 7) != 4 || !method || !caller ||
        Sha1::Compute(method->data(), method->size()) != kStencilMethodHash ||
        Sha1::Compute(caller->data(), caller->size()) != kStencilCallerHash) {
        return false;
    }

    // The checked method stays where it is (a private copy handed to the interpreter crashed it:
    // it looks the running method's owner up, 03/12/2026). When the layer is to pass, one byte of
    // the method is changed in place: the displacement of the cell test's conditional jump, so that
    // both outcomes reach the increment; the byte is put back when the layer's finish method is
    // looked up.
    test.method = original;
    return true;
}

void PS4_ABI FindStencilMethod(u64 klass, u64 key, s32 kind, u64* definition, s32* offset) noexcept {
    using FindMethod = void(PS4_ABI*)(u64, u64, s32, u64*, s32*);
    reinterpret_cast<FindMethod>(kFindScriptMethod)(klass, key, kind, definition, offset);
    if (kind != 0x11 || *definition == 0 ||
        (key != kStencilPrepareLayer && key != kStencilCoverage && key != kStencilFinishLayer)) {
        return;
    }

    auto& test = g_stencil_test;
    const u64 method_table = Read<u64>(*definition + 0x48).value_or(0);
    if (key == kStencilPrepareLayer && *offset == 0xC0) {
        if (!PrepareStencilCoverage(test, method_table)) {
            if (!test.warned) {
                LOG_WARN("stencil.test", "ferry coverage signature not found for this script");
                test.warned = true;
            }
            return;
        }
        test.layer = method_table == test.method_table ? test.layer + 1 : 1;
        test.method_table = method_table;
        test.pending = true;
        test.forced = false;
        test.stamps = 0;
        LOG_INFO("stencil.test", "layer %u started; waiting for paint", test.layer);
    } else if (test.pending && method_table == test.method_table) {
        if (key == kStencilCoverage && *offset == kStencilCoverageSlot &&
            test.stamps >= 30 && Log::Milliseconds() - test.first_stamp_ms >= 4000) {
            if (!test.forced) {
                test.forced = true;
                auto* branch = reinterpret_cast<u8*>(test.method + kStencilCellBranch + 2);
                test.saved_branch = *branch;
                *branch = 4;
                LOG_INFO("stencil.test", "layer %u coverage accepted after %u paint stamps", test.layer, test.stamps);
            }
        } else if (key == kStencilFinishLayer && *offset == 0xF0) {
            LOG_INFO("stencil.test", "layer %u passed the coverage gate (%s); running the game's transition",
                     test.layer, test.forced ? "test" : "native");
            if (test.forced) {
                *reinterpret_cast<u8*>(test.method + kStencilCellBranch + 2) = test.saved_branch;
            }
            test.pending = false;
        }
    }
}

void PS4_ABI QueueStencilStamp(u64 painter, const void* stamp) noexcept {
    using QueueStamp = void(PS4_ABI*)(u64, const void*);
    reinterpret_cast<QueueStamp>(kQueueSprayStamp)(painter, stamp);
    auto& test = g_stencil_test;
    if (test.pending && !test.forced && ++test.stamps == 1) {
        test.first_stamp_ms = Log::Milliseconds();
        LOG_INFO("stencil.test", "layer %u first paint stamp", test.layer);
    }
}

bool StencilTestRequested() {
    wchar_t enabled[2]{};
    return GetEnvironmentVariableW(L"SSN_TEST_STENCIL", enabled, std::size(enabled)) == 1 && enabled[0] == L'1';
}

struct Hook {
    u64 site, original, replacement;
    u8 opcode = 0xe8;
};

std::array<u8, 5> Branch(u8 opcode, u64 site, u64 destination) {
    std::array<u8, 5> bytes{opcode};
    const u32 displacement = static_cast<u32>(destination - site - bytes.size());
    std::memcpy(bytes.data() + 1, &displacement, sizeof(displacement));
    return bytes;
}

template <size_t N>
bool InstallHooks(const Hook (&hooks)[N]) {
    for (const Hook& h : hooks) {
        if (Read<std::array<u8, 5>>(h.site) != Branch(h.opcode, h.site, h.original)) {
            return false;
        }
    }
    const auto* main = Modules::Main();
    const u64 page = AddrSpace::Reserve(main->base + main->size + 0x4000000, AddrSpace::kPageSize,
                                        AddrSpace::kPageSize, false);
    const auto reachable = [page](const Hook& h) {
        const s64 offset = static_cast<s64>(page) - static_cast<s64>(h.site + 5);
        return offset >= std::numeric_limits<s32>::min() &&
               offset <= std::numeric_limits<s32>::max() - static_cast<s64>(N * 16);
    };
    if (!page || !std::all_of(std::begin(hooks), std::end(hooks), reachable) ||
        !AddrSpace::Commit(page, AddrSpace::kPageSize, AddrSpace::kRead | AddrSpace::kWrite)) {
        if (page) {
            AddrSpace::Release(page, AddrSpace::kPageSize);
        }
        return false;
    }
    for (size_t i = 0; i < N; ++i) {
        // jmp qword ptr [rip+0], then the host address. The original call supplies the return address.
        u8 stub[16]{0xff, 0x25, 0, 0, 0, 0};
        std::memcpy(stub + 6, &hooks[i].replacement, sizeof(u64));
        std::memcpy(reinterpret_cast<void*>(page + i * sizeof(stub)), stub, sizeof(stub));
    }
    if (!AddrSpace::Protect(page, AddrSpace::kPageSize, AddrSpace::kRead | AddrSpace::kExec)) {
        AddrSpace::Release(page, AddrSpace::kPageSize);
        return false;
    }
    FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<void*>(page), N * 16);
    std::array<DWORD, N> previous{};
    for (size_t i = 0; i < N; ++i) {
        if (!VirtualProtect(reinterpret_cast<void*>(hooks[i].site), 5, PAGE_EXECUTE_READWRITE, &previous[i])) {
            DWORD old;
            for (size_t j = i; j > 0; --j) {
                VirtualProtect(reinterpret_cast<void*>(hooks[j - 1].site), 5, previous[j - 1], &old);
            }
            AddrSpace::Release(page, AddrSpace::kPageSize);
            return false;
        }
    }
    for (size_t i = 0; i < N; ++i) {
        const Hook& h = hooks[i];
        const auto branch = Branch(h.opcode, h.site, page + i * 16);
        std::memcpy(reinterpret_cast<void*>(h.site), branch.data(), branch.size());
    }
    // Two calls can share a page. Finish every write, then unwind protection
    // changes in reverse order so that the first change restores the original protection.
    for (size_t i = N; i > 0; --i) {
        DWORD old;
        auto* site = reinterpret_cast<void*>(hooks[i - 1].site);
        VirtualProtect(site, 5, previous[i - 1], &old);
        FlushInstructionCache(GetCurrentProcess(), site, 5);
    }
    return true;
}

} // namespace

bool IsCapturingClothMotion() noexcept {
    return g_cloth_sample != nullptr;
}

void CaptureClothMotion(u32 solves, float step, bool fixed, const void* targets, const void* positions,
                        u32 iteration, u32 warmup_count, s32 volumes,
                        const ClothPenetration& before, const ClothPenetration& after) noexcept {
    if (auto* sample = g_cloth_sample) {
        LOG_INFO("cloth.probe",
                 "collision us=%llu update=%u state=%#llx data=%#llx iteration=%u/%u fixed=%u solves=%u "
                 "points=%u volumes=%d before_inside=%u before_pinned=%u before_max=%.6f before_mean=%.6f "
                 "before_movable_max=%.6f after_inside=%u after_pinned=%u after_max=%.6f after_mean=%.6f "
                 "after_movable_max=%.6f",
                 sample->time_us, sample->update, sample->state, sample->data, iteration + 1, warmup_count,
                 static_cast<u32>(fixed), solves, sample->count, volumes, before.count, before.pinned,
                 before.depth_max, before.count ? before.depth_sum / before.count : 0.0,
                 before.movable_depth_max, after.count, after.pinned, after.depth_max,
                 after.count ? after.depth_sum / after.count : 0.0, after.movable_depth_max);
        sample->solve_count += solves;
        sample->solver_step = step;
        sample->fixed |= fixed;
        const size_t bytes = sample->count * sizeof(ClothPoint);
        std::memcpy(sample->target.data(), targets, bytes);
        std::memcpy(sample->result.data(), positions, bytes);
        g_cloth_sample_ready = true;
    }
}

bool IsSupportedImage(const u8* file, size_t bytes) {
    const auto& config = Config::Get();
    return (config.stream_log || config.texture_timeline || config.moment_report || config.cloth_step_log_at ||
            config.upscaler_camera_cuts || config.fsr_fg_camera_info || !config.hero_put.empty() ||
            StencilTestRequested()) &&
           Sha1::ToHex(Sha1::Compute(file, bytes)) == "d0fce0094e27a31e866cce6e400b373144035770";
}

void Install(bool supported) {
    const auto& config = Config::Get();
    const bool stencil_test = StencilTestRequested();
    if (!config.stream_log && !config.texture_timeline && !config.moment_report && !config.cloth_step_log_at &&
        config.hero_put.empty() && !stencil_test) {
        return;
    }
    if (!supported || !Modules::Main() || Modules::Main()->base != AddrSpace::kImageBase) {
        if (stencil_test) {
            LOG_WARN("stencil.test", "the stencil test requires the supported 1.07 executable");
        }
        if (config.cloth_step_log_at) {
            LOG_WARN("cloth.probe", "cloth step logging requires the supported 1.07 executable");
        }
        if (config.stream_log || config.texture_timeline || config.moment_report) {
            LOG_WARN(kStreamLog, "fixed guest state and pack provenance are unknown for this executable");
        }
        if (!config.hero_put.empty()) {
            LOG_WARN("moment", "hero_put requires the supported 1.07 executable");
        }
        return;
    }
    if (stencil_test) {
        const Hook hooks[] = {
            {0x8001B0D11, kFindScriptMethod, reinterpret_cast<u64>(&FindStencilMethod)},
            {0x8000E9443, kQueueSprayStamp, reinterpret_cast<u64>(&QueueStencilStamp)},
        };
        if (InstallHooks(hooks)) {
            LOG_INFO("stencil.test", "ferry stencil test installed");
        } else {
            LOG_WARN("stencil.test", "ferry stencil test call signatures did not install");
        }
    }
    if (config.stream_log || config.moment_report) {
        const Hook hooks[] = {
            {0x80029CA50, kSelect, reinterpret_cast<u64>(&SelectAndSample)},
            {0x8000FA27E, kFindPack, reinterpret_cast<u64>(&FindTilePack)},
            {0x8000FF985, kFindPack, reinterpret_cast<u64>(&FindTilePack)},
            {0x80030C7FB, kQueueOpen, reinterpret_cast<u64>(&QueuePackOpen)},
        };
        g_installed = InstallHooks(hooks);
        if (!g_installed) {
            LOG_WARN(kStreamLog, "could not install the streaming snapshot hooks");
        }
    } else if (!config.hero_put.empty()) {
        const Hook hooks[] = {{0x80029CA50, kSelect, reinterpret_cast<u64>(&SelectAndSample)}};
        if (!InstallHooks(hooks)) {
            LOG_WARN("moment", "hero_put: the update hook could not be installed");
        }
    }
    if (config.moment_report) {
        wchar_t mode[8]{};
        const DWORD length = GetEnvironmentVariableW(L"SSN_TEST_WETNESS", mode, std::size(mode));
        wchar_t pokes[256]{};
        const DWORD pokes_length = GetEnvironmentVariableW(L"SSN_TEST_ENVIRONMENT", pokes, std::size(pokes));
        if (pokes_length != 0 && pokes_length < std::size(pokes)) {
            const wchar_t* at = pokes;
            while (*at != 0) {
                wchar_t* end = nullptr;
                const u32 offset = std::wcstoul(at, &end, 16);
                if (end == at || *end != L'=' || offset >= 0x400) {
                    break;
                }
                at = end + 1;
                EnvironmentPoke poke{offset, *at == L'i', 0.0f, 0};
                if (poke.integer) {
                    poke.i = std::wcstol(at + 1, &end, 10);
                } else {
                    poke.f = std::wcstof(at, &end);
                }
                g_environment_pokes.push_back(poke);
                at = *end == L',' ? end + 1 : end;
                if (*end != L',' ) {
                    break;
                }
            }
            LOG_INFO("moment", "environment test: %zu values written into the active preset each update",
                     g_environment_pokes.size());
        }
        wchar_t weather[32]{};
        const DWORD weather_length = GetEnvironmentVariableW(L"SSN_TEST_WEATHER", weather, std::size(weather));
        if (weather_length != 0 && weather_length < std::size(weather)) {
            g_weather_key = std::wcstoull(weather, nullptr, 16);
        }
        if (length != 0 || !g_environment_pokes.empty() || g_weather_key != 0) {
            if (length < std::size(mode) && std::wcscmp(mode, L"dry") == 0) {
                g_wetness_override = 0.0f;
            } else if (length < std::size(mode) && std::wcscmp(mode, L"wet") == 0) {
                g_wetness_override = 1.0f;
            } else if (length != 0) {
                LOG_WARN("moment", "SSN_TEST_WETNESS expects dry or wet");
            }
            if (g_wetness_override || !g_environment_pokes.empty() || g_weather_key != 0) {
                const Hook hooks[] = {
                    {0x80029CC58, kResolveEnvironment, reinterpret_cast<u64>(&ResolveEnvironmentForWetnessTest)},
                };
                if (InstallHooks(hooks)) {
                    LOG_INFO("moment", "wetness test: overriding resolved wetness to %g", g_wetness_override.value_or(-1.0f));
                } else {
                    g_environment_pokes.clear();
                    g_wetness_override.reset();
                    LOG_WARN("moment", "wetness test: the environment update hook could not be installed");
                }
            }
        }
    }
    if (config.cloth_step_log_at) {
        const Hook hooks[] = {
            {0x800071B6D, kClothStep, reinterpret_cast<u64>(&TraceClothStep)},
            {0x800071BB4, kClothStep, reinterpret_cast<u64>(&TraceClothStep)},
        };
        if (InstallHooks(hooks)) {
            g_cloth_motion.reserve(8192);
            Runtime::AddShutdownReport(SaveClothMotion);
            LOG_INFO("cloth.probe", "logging enabled for five seconds from second %u", config.cloth_step_log_at);
        } else {
            LOG_WARN("cloth.probe", "could not install the cloth step hooks");
        }
    }
    if (config.texture_timeline) {
        static Owners owners;
        g_owners.store(&owners, std::memory_order_release);
        const Hook hooks[] = {
            {0x80030EEFD, kRegister, reinterpret_cast<u64>(&RegisterTexture)},
            {0x8003103BB, kDetach, reinterpret_cast<u64>(&DetachTexture), 0xe9},
        };
        if (!InstallHooks(hooks)) {
            LOG_WARN("tex.timeline", "could not install the pack provenance hooks");
        }
    }
}

u32 Marks() {
    return g_marks.load(std::memory_order_relaxed);
}

bool Request() {
    g_marks.fetch_add(1, std::memory_order_relaxed);
    if (!g_installed.load(std::memory_order_acquire)) {
        try {
            WriteReport(Log::Microseconds(), false);
        } catch (...) {
            LOG_WARN("moment", "could not write the moment report");
        }
    } else {
        g_requested.store(true, std::memory_order_relaxed);
    }
    return true;
}

void RendererFrame(u64 frame, size_t pipelines_pending, size_t textures_pending) {
    AcquireSRWLockExclusive(&g_renderer_lock);
    g_renderer = {frame, pipelines_pending, textures_pending};
    ReleaseSRWLockExclusive(&g_renderer_lock);
    // The hero's place and facing every 5 s, when they changed, in the words --hero_put and --hero_face
    // take: any place of a play session can be reached again from its log (the owner, 12/12/2026).
    static u64 last_us = 0;
    static Point last_place{};
    static float last_yaw = 1e9f;
    const u64 now = Log::Microseconds();
    if (now - last_us < 5'000'000 || !g_installed.load(std::memory_order_acquire)) {
        return;
    }
    last_us = now;
    const u64 hero = Read<u64>(kHero).value_or(0);
    const auto place = hero != 0 ? ReadActorPosition(hero) : std::nullopt;
    const auto facing = hero != 0 ? ReadPoint(hero + 0x160) : std::nullopt;
    if (!place || !facing || std::hypot((*facing)[0], (*facing)[1]) <= 0.01f) {
        return;
    }
    const float yaw = std::atan2((*facing)[1], (*facing)[0]) * (180.0f / 3.14159265358979323846f);
    if (std::abs((*place)[0] - last_place[0]) + std::abs((*place)[1] - last_place[1]) +
                std::abs((*place)[2] - last_place[2]) < 1.0f &&
        std::abs(std::remainder(yaw - last_yaw, 360.0f)) < 2.0f) {
        return;
    }
    last_place = *place;
    last_yaw = yaw;
    LOG_INFO("moment", "pose at frame %llu: --hero_put=%.2f,%.2f,%.2f --hero_face=%.1f", frame, (*place)[0], (*place)[1],
             (*place)[2], yaw);
}

u64 ForegroundMenuId() {
    const auto menu = Read<u64>(kForegroundMenu);
    if (!menu || *menu == 0) {
        return 0;
    }
    const auto data = Read<u64>(*menu + 0x28);
    if (!data || *data == 0) {
        return 0;
    }
    return Read<u64>(*data + 0x18).value_or(0);
}

u64 TextureOwner(u64 address, u32 width, u32 height) {
    Owners* owners = g_owners.load(std::memory_order_acquire);
    if (owners && address != 0) {
        std::scoped_lock lock(owners->mutex);
        const auto at = owners->active.find({address, width, height});
        if (at != owners->active.end() && at->second.size() == 1) {
            return at->second.begin()->second;
        }
    }
    return 0;
}

} // namespace DebugMoment
