// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/debug_moment.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdio>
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

#include <windows.h>

#include "base/log.h"
#include "base/sha1.h"
#include "core/addrspace.h"
#include "core/modules.h"
#include "core/runtime.h"
#include "gpu/textures.h"

namespace DebugMoment {
namespace {

constexpr u64 kManager = 0x800E13C40;
constexpr u64 kSelect = 0x8000FD890;
constexpr u64 kFindPack = 0x800305520;
constexpr u64 kQueueOpen = 0x8001C17B0;
constexpr u64 kRegister = 0x80044F5B0;
constexpr u64 kDetach = 0x80044FC40;
constexpr char kStreamLog[] = "stream.log";

std::atomic<bool> g_installed{false};
std::atomic<bool> g_requested{false};
std::atomic<u32> g_marks{0};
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
    const auto menu = supported ? Read<u64>(0x801D1F800) : std::nullopt;
    const auto menu_data = Read<u64>(menu.value_or(0) + 0x28);
    const auto menu_id = Read<u64>(menu_data.value_or(0) + 0x18);
    const auto hero = supported ? Read<u64>(0x807F292B8) : std::nullopt;
    auto graffiti = supported ? Read<u64>(0x807F292F8) : std::nullopt;
    const u64 update = g_update.load(std::memory_order_relaxed);
    std::fprintf(out, "frame=%llu game_update=%llu us=%llu\npipelines_pending=%zu textures_pending=%zu\n"
                      "pause_count=%s foreground_menu=%s resource_id=%s movie_byte=%s\n"
                      "hero=%s water_word=%s\ngraffiti_head=%s\n",
                 renderer.frame, update, us, renderer.pipelines, renderer.textures,
                 Value(supported ? Read<s32>(0x801D1F7FC) : std::nullopt).c_str(), Pointer(menu).c_str(),
                 Value(menu_id).c_str(), Value(supported ? Read<u8>(0x801D1FB0A) : std::nullopt).c_str(),
                 Pointer(hero).c_str(),
                 Value(Read<s32>(hero.value_or(0) + 0x1ac4)).c_str(), Pointer(graffiti).c_str());
    // Where the hero stands (the actor's position at +0x120, in game units, 100 to a metre; in the
    // parent's space when +0xf0 says a parent transform is in use), so that a test can be put at
    // the place of a mark (hero_put).
    std::fprintf(out, "hero_position=%s %s %s hero_parent=%s hero_uses_parent=%s\n",
                 Value(Read<float>(hero.value_or(0) + 0x120)).c_str(), Value(Read<float>(hero.value_or(0) + 0x124)).c_str(),
                 Value(Read<float>(hero.value_or(0) + 0x128)).c_str(), Pointer(Read<u64>(hero.value_or(0) + 0x38)).c_str(),
                 Value(Read<u8>(hero.value_or(0) + 0xf0)).c_str());
    for (u32 i = 0; i < 64 && graffiti.value_or(0) != 0; ++i) {
        const u64 entry = *graffiti;
        std::fprintf(out, "graffiti[%u]=%s e4=%s e5=%s\n", i, Pointer(graffiti).c_str(),
                     Value(Read<u8>(entry + 0xe4)).c_str(), Value(Read<u8>(entry + 0xe5)).c_str());
        graffiti = Read<u64>(entry + 0x88);
    }
    if (!graffiti || *graffiti != 0) {
        std::fprintf(out, "graffiti_remainder=unknown\n");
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

// hero_put (test runs): from second hero_put_at, for 30 updates, the hero's position is written
// with the three numbers given (as hero_position of a mark has them). An experiment of 02/12/2026:
// whether the game keeps a position written this way is what the first run with it shows.
void PutHero() {
    static int left = -1; // -1: not started, 0: done
    const Config::Settings& config = Config::Get();
    if (left == 0 || config.hero_put.empty() || Log::Microseconds() < 1000000ull * config.hero_put_at) {
        return;
    }
    float to[3];
    if (std::swscanf(config.hero_put.c_str(), L"%f,%f,%f", &to[0], &to[1], &to[2]) != 3) {
        LOG_WARN("moment", "hero_put: want three numbers x,y,z");
        left = 0;
        return;
    }
    const auto hero = Read<u64>(0x807F292B8);
    const auto was = Read<float>(hero.value_or(0) + 0x120);
    if (!hero || *hero == 0 || !was) {
        return; // no hero yet: tried again in the next update
    }
    if (left < 0) {
        left = 30;
        LOG_INFO("moment", "hero_put: the hero at %#llx is put at %g %g %g (was at %g %g %g)", *hero, to[0], to[1], to[2],
                 *was, Read<float>(*hero + 0x124).value_or(0), Read<float>(*hero + 0x128).value_or(0));
    }
    std::memcpy(reinterpret_cast<void*>(*hero + 0x120), to, sizeof(to));
    if (--left == 0) {
        LOG_INFO("moment", "hero_put: done; the hero is at %g %g %g now", Read<float>(*hero + 0x120).value_or(0),
                 Read<float>(*hero + 0x124).value_or(0), Read<float>(*hero + 0x128).value_or(0));
    }
}

PS4_ABI void SelectAndSample(u64 manager) {
    g_update.fetch_add(1, std::memory_order_relaxed);
    PutHero();
    reinterpret_cast<void(PS4_ABI*)(u64)>(kSelect)(manager);
    try {
        const u64 us = Log::Microseconds();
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
        }
    } catch (...) {
        LOG_WARN(kStreamLog, "could not capture a queued tile open");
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

void CaptureClothMotion(u32 solves, float step, bool fixed, const void* targets, const void* positions) noexcept {
    if (auto* sample = g_cloth_sample) {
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
    return (config.stream_log || config.texture_timeline || config.moment_report || config.cloth_step_log_at) &&
           Sha1::ToHex(Sha1::Compute(file, bytes)) == "d0fce0094e27a31e866cce6e400b373144035770";
}

void Install(bool supported) {
    const auto& config = Config::Get();
    if (!config.stream_log && !config.texture_timeline && !config.moment_report && !config.cloth_step_log_at) {
        return;
    }
    if (!supported || !Modules::Main() || Modules::Main()->base != AddrSpace::kImageBase) {
        if (config.cloth_step_log_at) {
            LOG_WARN("cloth.probe", "cloth step logging requires the supported 1.07 executable");
        }
        if (config.stream_log || config.texture_timeline || config.moment_report) {
            LOG_WARN(kStreamLog, "fixed guest state and pack provenance are unknown for this executable");
        }
        return;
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
}

u64 ForegroundMenuId() {
    const auto menu = Read<u64>(0x801D1F800);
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
