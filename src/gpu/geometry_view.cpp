// SPDX-License-Identifier: GPL-3.0-or-later
#include "gpu/geometry_view.h"

#include <bit>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <map>
#include <vector>

#include <windows.h>

#include "base/log.h"
#include "base/png.h"
#include "core/runtime.h"
#include "gpu/gcn_interp.h"
#include "host/presenter.h"
#include "kernel/memory.h"
#include "libs/gnm_pm4.h"

// Register numbers used here (the GPU's, relative to their space; see also gnm_census.cpp):
//
//   context  0x00D screen scissor bottom-right     0x010 depth info (bits 0..1: 0 = no depth)
//            0x08E colour target write mask        0x102 number added to every index
//            0x10F..0x114 viewport: x scale, x offset, y scale, y offset, z scale, z offset
//            0x200 depth control (bits 4..6: compare function, 4 and 6 = "greater")
//            0x318 + 15 * n colour target n base
//   shader   0x048 / 0x049 vertex program address, 0x04C..0x05B its 16 user-data registers
//   user     0x242 primitive type (4 = triangle list)
namespace Gpu::GeometryView {
namespace {

constexpr const char* kLog = "gpu.geometry";
constexpr u32 kWidth = Host::Presenter::kPictureWidth;
constexpr u32 kHeight = Host::Presenter::kPictureHeight;
constexpr u32 kSpaceSize = 0x400;
constexpr u32 kMaxVerticesPerDraw = 1u << 20;
constexpr u32 kMaxInstances = 256;
constexpr float kNoDepth = -1.0e30f;

struct Vertex {
    float x, y, z, w; // x, y in picture pixels; z as the depth buffer sees it; w = distance
    u8 state;         // 0 = not computed, 1 = fine, 2 = the program failed or the vertex is behind
};

struct State {
    bool enabled = false;
    u32 every = 0;
    u32 saves_left = 0;
    u64 frame = 1;
    bool capturing = false;

    u32 sh[kSpaceSize] = {};
    u32 ctx[kSpaceSize] = {};
    u32 uconfig[kSpaceSize] = {};
    u32 index_type = 0; // 0 = 16-bit, 1 = 32-bit
    u32 instances = 1;
    bool nearer_is_greater = false;

    std::vector<u32> picture;
    std::vector<float> depth;
    std::map<u64, Gcn::RunReport> failed_programs;

    // Of the frame being drawn.
    u32 draws = 0, draws_skipped = 0, triangles = 0, triangles_behind = 0;
    u64 vertices = 0;
    u64 start_ticks = 0;
};

State& GetState() {
    static State* state = new State;
    return *state;
}

float F(u32 bits) { return std::bit_cast<float>(bits); }

bool Readable(u64 address, u64 size) {
    Kernel::Memory::Mapping mapping;
    return Kernel::Memory::Find(address, &mapping) && !mapping.reserved_only &&
           address + size <= mapping.address + mapping.size;
}

void BeginPicture(State& s) {
    s.picture.assign(static_cast<size_t>(kWidth) * kHeight, 0);
    s.depth.assign(static_cast<size_t>(kWidth) * kHeight, kNoDepth);
    for (u32 y = 0; y < kHeight; ++y) { // a dark sky that is a little lighter at the top
        const u32 level = 34 - 16 * y / kHeight;
        const u32 colour = 0xFF000000u | (level << 16) | ((level + 3) << 8) | (level + 10);
        for (u32 x = 0; x < kWidth; ++x) {
            s.picture[static_cast<size_t>(y) * kWidth + x] = colour;
        }
    }
    s.draws = s.draws_skipped = s.triangles = s.triangles_behind = 0;
    s.vertices = 0;
    s.start_ticks = GetTickCount64();
}

// The scene's geometry: full-size passes with a depth buffer that write the material targets
// (three or more colour targets).
bool IsScenePass(const State& s) {
    if ((s.ctx[0x00D] & 0xFFFF) != 1920 || (s.ctx[0x00D] >> 16) != 1080 || (s.ctx[0x010] & 3) == 0) {
        return false;
    }
    u32 targets = 0;
    for (u32 n = 0; n < 8; ++n) {
        if (((s.ctx[0x08E] >> (4 * n)) & 0xF) != 0 && s.ctx[0x318 + 15 * n] != 0) {
            ++targets;
        }
    }
    return targets >= 3;
}

void FillTriangle(State& s, const Vertex& a, const Vertex& b, const Vertex& c, bool greater) {
    const float area = (b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x);
    if (std::fabs(area) < 1.0e-6f) {
        return;
    }
    float min_x = std::fmin(a.x, std::fmin(b.x, c.x)), max_x = std::fmax(a.x, std::fmax(b.x, c.x));
    float min_y = std::fmin(a.y, std::fmin(b.y, c.y)), max_y = std::fmax(a.y, std::fmax(b.y, c.y));
    if (max_x < 0 || max_y < 0 || min_x >= kWidth || min_y >= kHeight) {
        return;
    }
    const s32 x0 = static_cast<s32>(std::fmax(min_x, 0.0f));
    const s32 y0 = static_cast<s32>(std::fmax(min_y, 0.0f));
    const s32 x1 = static_cast<s32>(std::fmin(max_x, static_cast<float>(kWidth - 1)));
    const s32 y1 = static_cast<s32>(std::fmin(max_y, static_cast<float>(kHeight - 1)));

    // One shade per triangle: how much it faces the viewer. Positions are rebuilt in view space
    // from the pixel position and the distance, assuming a view about 53 degrees tall.
    const float focal = static_cast<float>(kHeight);
    const auto view = [&](const Vertex& p, float out[3]) {
        out[0] = (p.x - kWidth * 0.5f) * p.w / focal;
        out[1] = (p.y - kHeight * 0.5f) * p.w / focal;
        out[2] = p.w;
    };
    float va[3], vb[3], vc[3];
    view(a, va), view(b, vb), view(c, vc);
    const float e1[3] = {vb[0] - va[0], vb[1] - va[1], vb[2] - va[2]};
    const float e2[3] = {vc[0] - va[0], vc[1] - va[1], vc[2] - va[2]};
    float n[3] = {e1[1] * e2[2] - e1[2] * e2[1], e1[2] * e2[0] - e1[0] * e2[2],
                  e1[0] * e2[1] - e1[1] * e2[0]};
    const float n_length = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
    const float centre[3] = {(va[0] + vb[0] + vc[0]) / 3, (va[1] + vb[1] + vc[1]) / 3,
                             (va[2] + vb[2] + vc[2]) / 3};
    const float c_length =
        std::sqrt(centre[0] * centre[0] + centre[1] * centre[1] + centre[2] * centre[2]);
    float facing = 0.5f;
    if (n_length > 0 && c_length > 0) {
        facing = std::fabs(n[0] * centre[0] + n[1] * centre[1] + n[2] * centre[2]) /
                 (n_length * c_length);
    }
    const float distance = centre[2];
    // The game's unit is the centimetre: the haze becomes visible some tens of metres away.
    const float haze = 0.6f * (1.0f - std::exp(-distance / 6000.0f));
    const float grey = 45.0f + 190.0f * facing;
    const u32 red = static_cast<u32>(grey + (150.0f - grey) * haze);
    const u32 green = static_cast<u32>(grey + (170.0f - grey) * haze);
    const u32 blue = static_cast<u32>(grey + (200.0f - grey) * haze);
    const u32 colour = 0xFF000000u | (red << 16) | (green << 8) | blue;

    const float inverse_area = 1.0f / area;
    for (s32 y = y0; y <= y1; ++y) {
        const float py = static_cast<float>(y) + 0.5f;
        for (s32 x = x0; x <= x1; ++x) {
            const float px = static_cast<float>(x) + 0.5f;
            const float w0 = ((b.x - px) * (c.y - py) - (b.y - py) * (c.x - px)) * inverse_area;
            const float w1 = ((c.x - px) * (a.y - py) - (c.y - py) * (a.x - px)) * inverse_area;
            const float w2 = 1.0f - w0 - w1;
            if (w0 < 0 || w1 < 0 || w2 < 0) {
                continue;
            }
            const float z = w0 * a.z + w1 * b.z + w2 * c.z;
            float& stored = s.depth[static_cast<size_t>(y) * kWidth + x];
            if (stored != kNoDepth && (greater ? z <= stored : z >= stored)) {
                continue;
            }
            stored = z;
            s.picture[static_cast<size_t>(y) * kWidth + x] = colour;
        }
    }
}

// `index_address` 0 = the indices are 0, 1, 2, ... (a draw without an index buffer).
void Draw(State& s, u64 index_address, u32 index_count) {
    if (!IsScenePass(s)) {
        return;
    }
    ++s.draws;
    const u64 program = (static_cast<u64>(s.sh[Pm4::kShPgmLoVs]) << 8) |
                        (static_cast<u64>(s.sh[Pm4::kShPgmLoVs + 1] & 0xFF) << 40);
    const u32 index_bytes = s.index_type == 1 ? 4 : 2;
    // Draws of one or two triangles in these passes are screen-covering helpers, not scenery.
    if (s.uconfig[0x242] != 4 || index_count <= 6 || program == 0 ||
        s.failed_programs.count(program) != 0 ||
        (index_address != 0 && !Readable(index_address, static_cast<u64>(index_count) * index_bytes))) {
        ++s.draws_skipped;
        return;
    }
    const auto index_at = [&](u32 i) -> u32 {
        if (index_address == 0) {
            return i;
        }
        if (index_bytes == 2) {
            u16 value;
            std::memcpy(&value, reinterpret_cast<const void*>(index_address + 2ull * i), 2);
            return value;
        }
        u32 value;
        std::memcpy(&value, reinterpret_cast<const void*>(index_address + 4ull * i), 4);
        return value;
    };
    u32 low = 0xFFFFFFFFu, high = 0;
    for (u32 i = 0; i < index_count; ++i) {
        const u32 index = index_at(i);
        low = index < low ? index : low;
        high = index > high ? index : high;
    }
    if (high - low >= kMaxVerticesPerDraw) {
        ++s.draws_skipped;
        return;
    }
    const u32 index_offset = s.ctx[0x102];
    const float x_scale = F(s.ctx[0x10F]), x_offset = F(s.ctx[0x110]);
    const float y_scale = F(s.ctx[0x111]), y_offset = F(s.ctx[0x112]);
    const float z_scale = F(s.ctx[0x113]), z_offset = F(s.ctx[0x114]);
    // Which way "nearer" goes is taken from the draws that say it (less or greater); draws that
    // test for equality or not at all keep the direction of the ones before them.
    const u32 z_function = (s.ctx[0x200] >> 4) & 7;
    if (z_function == 4 || z_function == 6) {
        s.nearer_is_greater = true;
    } else if (z_function == 1 || z_function == 3) {
        s.nearer_is_greater = false;
    }
    const bool greater = s.nearer_is_greater;
    const float to_picture_x = static_cast<float>(kWidth) / 1920.0f;
    const float to_picture_y = static_cast<float>(kHeight) / 1080.0f;

    std::vector<Vertex> cache(high - low + 1);
    const u32 instances = s.instances == 0 ? 1 : (s.instances > kMaxInstances ? kMaxInstances : s.instances);
    for (u32 instance = 0; instance < instances; ++instance) {
        if (instance != 0) {
            std::memset(cache.data(), 0, cache.size() * sizeof(Vertex));
        }
        const auto vertex = [&](u32 index) -> const Vertex& {
            Vertex& v = cache[index - low];
            if (v.state != 0) {
                return v;
            }
            float position[4];
            const Gcn::RunReport report = Gcn::RunVertexProgram(
                program, &s.sh[0x04C], index + index_offset, instance, position);
            ++s.vertices;
            if (report.status != Gcn::RunStatus::Ok) {
                if (s.failed_programs.emplace(program, report).second) {
                    LOG_WARN(kLog, "vertex program at %#llx: %s (instruction %#010x at +%#x); its "
                                   "draws are left out",
                             program, Gcn::StatusName(report.status), report.word, report.offset);
                }
                v.state = 2;
                return v;
            }
            if (!(position[3] > 1.0e-5f)) {
                v.state = 2; // behind the viewer: triangles that reach there are dropped for now
                v.w = 0;
                return v;
            }
            const float inverse_w = 1.0f / position[3];
            v.x = (position[0] * inverse_w * x_scale + x_offset) * to_picture_x;
            v.y = (position[1] * inverse_w * y_scale + y_offset) * to_picture_y;
            v.z = position[2] * inverse_w * z_scale + z_offset;
            v.w = position[3];
            v.state = 1;
            return v;
        };
        for (u32 i = 0; i + 2 < index_count; i += 3) {
            const Vertex& a = vertex(index_at(i));
            const Vertex& b = vertex(index_at(i + 1));
            const Vertex& c = vertex(index_at(i + 2));
            if (s.failed_programs.count(program) != 0) {
                return;
            }
            if (a.state != 1 || b.state != 1 || c.state != 1) {
                ++s.triangles_behind;
                continue;
            }
            ++s.triangles;
            FillTriangle(s, a, b, c, greater);
        }
    }
}

void EndPicture(State& s) {
    const u64 elapsed = GetTickCount64() - s.start_ticks;
    Host::Presenter::ShowPicture(s.picture.data());
    LOG_INFO(kLog, "frame %llu: %u scene draws (%u left out), %llu vertices run, %u triangles "
                   "filled, %u dropped behind the viewer, %llu ms",
             s.frame, s.draws, s.draws_skipped, s.vertices, s.triangles, s.triangles_behind,
             elapsed);
    if (s.saves_left != 0) {
        --s.saves_left;
        const std::wstring folder = Config::Get().root_dir + L"\\local\\captures";
        std::error_code ignored;
        std::filesystem::create_directories(folder, ignored);
        wchar_t name[64];
        std::swprintf(name, std::size(name), L"\\geometry-%llu.png", s.frame);
        if (!Png::Write(folder + name, s.picture.data(), kWidth, kHeight)) {
            LOG_WARN(kLog, "the picture could not be saved");
        }
    }
}

} // namespace

bool Enabled() {
    static const bool configured = [] {
        State& s = GetState();
        s.every = Config::Get().geometry_view;
        s.saves_left = Config::Get().geometry_save;
        s.enabled = s.every != 0;
        if (s.enabled) {
            LOG_INFO(kLog, "geometry view: every %u frame(s) the scene is drawn on the CPU", s.every);
        }
        return s.enabled;
    }();
    return configured;
}

void OnPacket(u32 header, const u32* body, u32 body_words) {
    State& s = GetState();
    const u32 op = Pm4::PacketOp(header);
    switch (op) {
    case Pm4::kOpSetShReg:
    case Pm4::kOpSetContextReg:
    case Pm4::kOpSetUconfigReg: {
        if (body_words < 2) {
            break;
        }
        u32* space = op == Pm4::kOpSetShReg ? s.sh : op == Pm4::kOpSetContextReg ? s.ctx : s.uconfig;
        const u32 first = body[0] & 0xFFFF;
        for (u32 k = 1; k < body_words && first + k - 1 < kSpaceSize; ++k) {
            space[first + k - 1] = body[k];
        }
        break;
    }
    case Pm4::kOpNop:
        if (body_words >= 2 && (body[0] & 0xFFFF0000u) == Pm4::kMarkContextUpdate) {
            const u32 first = body[0] & 0xFFFF;
            for (u32 k = 1; k < body_words && first + k - 1 < kSpaceSize; ++k) {
                s.ctx[first + k - 1] = body[k];
            }
        }
        break;
    case Pm4::kOpIndexType:
        if (body_words >= 1) {
            s.index_type = body[0] & 3;
        }
        break;
    case Pm4::kOpNumInstances:
        if (body_words >= 1) {
            s.instances = body[0];
        }
        break;
    case Pm4::kOpDrawIndex2:
        if (s.capturing && body_words >= 4) {
            Draw(s, body[1] | (static_cast<u64>(body[2]) << 32), body[3]);
        }
        break;
    case Pm4::kOpDrawIndexAuto:
        if (s.capturing && body_words >= 1) {
            Draw(s, 0, body[0]);
        }
        break;
    default:
        break;
    }
}

void OnFlip() {
    State& s = GetState();
    if (s.capturing) {
        EndPicture(s);
    }
    s.frame += 1;
    s.capturing = s.every != 0 && s.frame % s.every == 0;
    if (s.capturing) {
        BeginPicture(s);
    }
}

} // namespace Gpu::GeometryView
