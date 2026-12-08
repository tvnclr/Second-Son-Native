// SPDX-License-Identifier: GPL-3.0-or-later
// Replay: recording a few frames of the live game and playing them back without it (replay.h).
#include "core/replay.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include <windows.h>

#include "base/log.h"
#include "core/addrspace.h"
#include "core/runtime.h"
#include "gpu/renderer.h"
#include "host/gamepad.h"
#include "kernel/memory.h"
#include "libs/gnm_gpu.h"
#include "libs/videoout.h"

namespace Replay {
namespace {

constexpr const char* kLog = "replay";
constexpr u32 kFormat = 1;                // of the files below; a recording of another format is refused
constexpr u32 kEventMagic = 0x52455654u;  // "TVER": the start of every event
constexpr u64 kPage = 0x1000;
constexpr u64 kZeroPage = 1;              // in a page's tag (its address): the page is all zero
constexpr u64 kEndTag = ~0ull;            // the end of the snapshot's pages

enum Kind : u32 { kCallStart = 1, kGraphics, kCompute, kSubmitsDone, kWait, kMappings, kPictureRelease };

// One event in events.bin, followed by `extra` bytes (kMappings: the mappings) and `pages` pages
// (a u64 tag, then 4096 bytes unless the tag says the page is all zero).
struct EventHead {
    u32 magic;
    u32 kind;
    u64 gap_us; // the time between the end of the event before and this one (the game's own)
    u64 a, b;   // kGraphics: draw buffer, constant buffer; kCompute: words; kWait: address, waited us
                // kPictureRelease: address, bytes
    u32 c, d;   // kGraphics: their word counts; kCompute: words, pipe; kCallStart: compute; kWait: outcome
    u32 pages;
    u32 extra;
};

std::atomic<int> g_mode{0}; // 0 nothing, 1 recording, 2 playing
std::atomic<bool> g_flip_seen{false};
std::atomic<bool> g_started{false};
// Request: a recording asked for by the running game (an F8 mark).
std::atomic<bool> g_requested{false};
std::mutex g_request_lock;
std::wstring g_request_folder;
u32 g_request_frames = 0;
// The proof picture of a recording made while running (replay_live_picture): gpu_save and
// gpu_frame_at are set for its last frame and put back once that frame has gone. Left set, the
// renderer kept waiting for every frame's end (no PresentAhead: about 3.5 ms more a frame in the
// city) until the program closed: the slowdown after each F8 the owner saw on 07-08/12/2026.
bool g_picture_restore = false;
u64 g_picture_frame = 0;
u32 g_picture_old_save = 0;
u32 g_picture_old_frame_at = 0;

std::wstring Folder(const std::wstring& name) {
    std::filesystem::path path = name;
    if (path.is_absolute()) {
        return path.wstring();
    }
    return (std::filesystem::path(Config::Get().root_dir) / L"local" / L"captures" / L"replay" / name).wstring();
}

u64 Microseconds() {
    static const LARGE_INTEGER frequency = [] {
        LARGE_INTEGER f;
        QueryPerformanceFrequency(&f);
        return f;
    }();
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    const u64 ticks = static_cast<u64>(now.QuadPart), rate = static_cast<u64>(frequency.QuadPart);
    return ticks / rate * 1'000'000 + ticks % rate * 1'000'000 / rate; // no overflow after days (review N3)
}

bool AllZero(const u8* page) {
    const u64* words = reinterpret_cast<const u64*>(page);
    for (u32 i = 0; i < kPage / 8; ++i) {
        if (words[i] != 0) {
            return false;
        }
    }
    return true;
}

// The ranges of the game's memory the card sees (mappings with memory behind them and a GPU bit).
std::vector<std::pair<u64, u64>> GpuRanges(const std::vector<Kernel::Memory::Mapping>& mappings) {
    std::vector<std::pair<u64, u64>> ranges;
    for (const Kernel::Memory::Mapping& m : mappings) {
        if (!m.reserved_only && (m.prot & (Kernel::Memory::kProtGpuRead | Kernel::Memory::kProtGpuWrite)) != 0) {
            if (!ranges.empty() && ranges.back().second == m.address) {
                ranges.back().second = m.address + m.size;
            } else {
                ranges.push_back({m.address, m.address + m.size});
            }
        }
    }
    return ranges;
}

bool Inside(const std::vector<std::pair<u64, u64>>& ranges, u64 page) {
    const auto after = std::upper_bound(ranges.begin(), ranges.end(), std::make_pair(page, ~0ull));
    return after != ranges.begin() && page < std::prev(after)->second;
}

// The committed, readable pieces of the runtime area (the flip labels live there).
std::vector<std::pair<u64, u64>> RuntimeRegions() {
    std::vector<std::pair<u64, u64>> regions;
    for (u64 at = AddrSpace::kRuntimeBase; at < AddrSpace::kRuntimeBase + AddrSpace::kRuntimeSize;) {
        MEMORY_BASIC_INFORMATION info{};
        if (VirtualQuery(reinterpret_cast<const void*>(at), &info, sizeof(info)) == 0) {
            break;
        }
        const u64 base = reinterpret_cast<u64>(info.BaseAddress), end = base + info.RegionSize;
        const DWORD readable = PAGE_READONLY | PAGE_READWRITE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE;
        if (info.State == MEM_COMMIT && (info.Protect & readable) != 0 && (info.Protect & PAGE_GUARD) == 0) {
            regions.push_back({std::max(base, at), std::min<u64>(end, AddrSpace::kRuntimeBase + AddrSpace::kRuntimeSize)});
        }
        at = end;
    }
    return regions;
}

struct Writer {
    FILE* file = nullptr;
    u64 bytes = 0;
    bool failed = false;
    void Put(const void* data, size_t size) {
        if (file == nullptr || failed) {
            return;
        }
        failed = std::fwrite(data, 1, size, file) != size;
        bytes += size;
    }
    template <typename T>
    void Put(const T& value) {
        Put(&value, sizeof(T));
    }
    // One page: its tag, and its bytes unless they are all zero.
    void Page(u64 address) {
        const u8* bytes_at = reinterpret_cast<const u8*>(address);
        if (AllZero(bytes_at)) {
            Put(address | kZeroPage);
        } else {
            Put(address);
            Put(bytes_at, kPage);
        }
    }
};

bool WriteFile(const std::wstring& path, const void* data, size_t size) {
    FILE* file = _wfopen(path.c_str(), L"wb");
    if (file == nullptr) {
        return false;
    }
    const bool ok = std::fwrite(data, 1, size, file) == size;
    return std::fclose(file) == 0 && ok;
}

bool ReadWhole(const std::wstring& path, std::vector<u8>* out) {
    FILE* file = _wfopen(path.c_str(), L"rb");
    if (file == nullptr) {
        return false;
    }
    _fseeki64(file, 0, SEEK_END);
    const s64 size = _ftelli64(file);
    _fseeki64(file, 0, SEEK_SET);
    out->resize(size > 0 ? static_cast<size_t>(size) : 0);
    const bool ok = size >= 0 && std::fread(out->data(), 1, out->size(), file) == out->size();
    std::fclose(file);
    return ok;
}

// ---------------------------------------------------------------------------------------------
// Recording
// ---------------------------------------------------------------------------------------------

struct Recorder {
    std::wstring folder;
    Writer events;
    std::vector<Kernel::Memory::Mapping> mappings;
    std::vector<std::pair<u64, u64>> ranges; // the card-visible ones, merged
    u64 mapping_changes = 0;
    std::mutex taken_lock;
    std::vector<u64> taken; // pages Take or Forget cleared since the last event (AddrSpace's hook)
    std::vector<u64> forced; // pages the port itself wrote since the last event (NotePortWrite)
    std::vector<u64> found; // scratch
    std::unordered_map<u64, u32> slot_of; // a recorded page: its place in `copies`
    std::vector<u8> copies;               // the bytes each page had when it was last recorded
    u64 last_end = 0;
    u32 flips = 0, frames = 0;
    u64 start_frame = 0, start_us = 0;
    u64 event_count = 0, page_count = 0, waits = 0;
};

Recorder& Rec() {
    static Recorder* recorder = new Recorder;
    return *recorder;
}

void NoteTaken(const u64* pages, size_t count) {
    Recorder& r = Rec();
    std::lock_guard guard(r.taken_lock);
    r.taken.insert(r.taken.end(), pages, pages + count);
}

// Every page of the card-visible memory written since the last event: those still noted by
// Windows, and those the renderer took (cleared) meanwhile.
void WrittenPages(Recorder& r) {
    r.found.clear();
    std::vector<u64> pages(1u << 16);
    for (const auto& [start, end] : r.ranges) {
        for (u64 at = start; at < end;) {
            const size_t count = AddrSpace::PeekWrittenPages(at, end - at, pages.data(), pages.size());
            r.found.insert(r.found.end(), pages.begin(), pages.begin() + static_cast<std::ptrdiff_t>(count));
            if (count < pages.size()) {
                break;
            }
            at = pages[count - 1] + kPage;
        }
    }
    {
        std::lock_guard guard(r.taken_lock);
        r.found.insert(r.found.end(), r.taken.begin(), r.taken.end());
        r.taken.clear();
        for (const u64 page : r.forced) { // written by the port itself: recorded whatever their bytes
            r.slot_of.erase(page);
            r.found.push_back(page);
        }
        r.forced.clear();
    }
    std::sort(r.found.begin(), r.found.end());
    r.found.erase(std::unique(r.found.begin(), r.found.end()), r.found.end());
    r.found.erase(std::remove_if(r.found.begin(), r.found.end(), [&](u64 page) { return !Inside(r.ranges, page); }),
                  r.found.end());
}

// Of the pages found, only those whose bytes differ from what was recorded of them last: a page
// stays noted as written until the renderer takes it (once a frame for most), and recording it
// again at every call made 5.4 GB in 20 frames on the rooftop (27/11/2026).
void KeepChanged(Recorder& r) {
    size_t kept = 0;
    for (const u64 page : r.found) {
        const u8* now = reinterpret_cast<const u8*>(page);
        const auto [at, added] = r.slot_of.try_emplace(page, static_cast<u32>(r.copies.size() / kPage));
        if (added) {
            r.copies.resize(r.copies.size() + kPage);
        } else if (std::memcmp(r.copies.data() + static_cast<u64>(at->second) * kPage, now, kPage) == 0) {
            continue;
        }
        std::memcpy(r.copies.data() + static_cast<u64>(at->second) * kPage, now, kPage);
        r.found[kept++] = page;
    }
    r.found.resize(kept);
}

void PutMappings(Writer& w, const std::vector<Kernel::Memory::Mapping>& mappings) {
    for (const Kernel::Memory::Mapping& m : mappings) {
        w.Put(m);
    }
}

void CaptureInside(Kind kind, u64 a, u64 b, u32 c, u32 d) {
    Recorder& r = Rec();
    const u64 now = Microseconds();
    if (Kernel::Memory::Changes() != r.mapping_changes) { // the game mapped, unmapped or protected meanwhile
        r.mapping_changes = Kernel::Memory::Changes();
        const std::vector<Kernel::Memory::Mapping> before = std::move(r.mappings);
        r.mappings = Kernel::Memory::All();
        r.ranges = GpuRanges(r.mappings);
        // The replay makes a changed or new mapping afresh (zero-filled): every page of each
        // card-visible one goes with the event (twelfth review, B3). What was recorded of pages
        // before is forgotten, so that a page written again with old bytes is recorded too (R2).
        std::vector<std::pair<u64, u64>> fresh;
        for (const Kernel::Memory::Mapping& m : r.mappings) {
            const bool same = std::any_of(before.begin(), before.end(), [&](const Kernel::Memory::Mapping& o) {
                return o.address == m.address && o.size == m.size && o.reserved_only == m.reserved_only &&
                       o.prot == m.prot;
            });
            if (!same && !m.reserved_only &&
                (m.prot & (Kernel::Memory::kProtGpuRead | Kernel::Memory::kProtGpuWrite)) != 0) {
                fresh.push_back({m.address, m.address + m.size});
            }
        }
        u64 pages = 0;
        for (const auto& [start, end] : fresh) {
            pages += (end - start) / kPage;
        }
        r.slot_of.clear();
        r.copies.clear();
        EventHead head{kEventMagic, kMappings, 0, 0, 0, 0, 0, static_cast<u32>(pages),
                       static_cast<u32>(r.mappings.size() * sizeof(Kernel::Memory::Mapping))};
        r.events.Put(head);
        PutMappings(r.events, r.mappings);
        for (const auto& [start, end] : fresh) {
            for (u64 page = start; page < end; page += kPage) {
                r.events.Page(page);
            }
        }
        r.page_count += pages;
        ++r.event_count;
    }
    // The start and the end of a call read nothing of the memory: its pages go with the submission
    // or the wait that comes next.
    r.found.clear();
    if (kind == kGraphics || kind == kCompute || kind == kWait) {
        WrittenPages(r);
        KeepChanged(r);
    }
    EventHead head{kEventMagic, kind, r.last_end != 0 && now > r.last_end ? now - r.last_end : 0, a, b, c, d,
                   static_cast<u32>(r.found.size()), 0};
    r.events.Put(head);
    for (const u64 page : r.found) {
        r.events.Page(page); // read now: the bytes the game has written by this point
    }
    r.page_count += r.found.size();
    ++r.event_count;
}

void Finish() {
    Recorder& r = Rec();
    g_mode.store(0, std::memory_order_release);
    AddrSpace::SetTakenHook(nullptr);
    if (r.events.file != nullptr) {
        std::fclose(r.events.file);
        r.events.file = nullptr;
    }
    if (!r.events.failed) { // the mark a replay asks for: everything was written (twelfth review, B4)
        if (FILE* header = _wfopen((r.folder + L"\\header.txt").c_str(), L"ab"); header != nullptr) {
            std::fputs("complete: 1\n", header);
            std::fclose(header);
        }
    }
    LOG_INFO(kLog, "recording done: %u frames from frame %llu, %llu events (%llu waits), %llu pages (%llu MiB) in "
                   "%.1f s, in %ls%s",
             r.flips, r.start_frame, r.event_count, r.waits, r.page_count, r.events.bytes >> 20,
             static_cast<double>(Microseconds() - r.start_us) / 1e6, r.folder.c_str(),
             r.events.failed ? "; WRITING FAILED" : "");
}

// One event recorded. No exception may leave into the game's call (AGENTS.md): running out of
// memory while recording ends the recording, marked as failed (review N5).
void Capture(Kind kind, u64 a, u64 b, u32 c, u32 d) {
    try {
        CaptureInside(kind, a, b, c, d);
    } catch (const std::exception& error) {
        LOG_ERROR(kLog, "recording stopped: %s", error.what());
        Rec().events.failed = true;
        Finish();
    }
}

// ---------------------------------------------------------------------------------------------
// Playing
// ---------------------------------------------------------------------------------------------

struct Player {
    std::vector<u8> events; // the whole of events.bin
    size_t at = 0;          // the next event in it
    // The wait the walker is in, when its event is the next one.
    bool wait_applied = false;
    u64 wait_first_us = 0;
    u64 diverged = 0, waits_other_way = 0, waits = 0;
    // Per frame (between flips): when it ended, and the time spent inside the calls.
    u64 inside_us = 0, frame_start_us = 0;
    std::vector<std::pair<u64, u64>> frames; // (frame time, time inside the calls), microseconds
};

Player& Play_() {
    static Player* player = new Player;
    return *player;
}

[[noreturn]] void Fail(const char* what, const std::wstring& detail = L"");

const EventHead* Peek(Player& p) {
    if (p.at + sizeof(EventHead) > p.events.size()) {
        return nullptr;
    }
    const EventHead* head = reinterpret_cast<const EventHead*>(p.events.data() + p.at);
    if (head->magic != kEventMagic) {
        return nullptr;
    }
    if (p.at + sizeof(EventHead) + head->extra > p.events.size()) {
        Fail("events.bin is cut short (inside an event)");
    }
    return head;
}

// Writes an event's pages into the game's memory (Windows notes them as written, so the renderer
// finds them as it found them live) and moves past the event.
void ApplyAndSkip(Player& p) {
    const EventHead* head = Peek(p);
    size_t at = p.at + sizeof(EventHead) + head->extra;
    // replay_skip_pages (a test that the replay's proof can fail): the submissions' pages are left
    // out, the waits' are kept.
    const bool write = !(Config::Get().replay_skip_pages && (head->kind == kGraphics || head->kind == kCompute));
    for (u32 n = 0; n < head->pages; ++n) {
        u64 tag = 0;
        if (at + 8 > p.events.size()) {
            Fail("events.bin is cut short (inside an event's pages)");
        }
        std::memcpy(&tag, p.events.data() + at, 8);
        at += 8;
        if ((tag & kZeroPage) == 0 && at + kPage > p.events.size()) {
            Fail("events.bin is cut short (inside a page)");
        }
        u8* page = reinterpret_cast<u8*>(tag & ~kZeroPage);
        if ((tag & kZeroPage) != 0) {
            if (write) {
                std::memset(page, 0, kPage);
            }
        } else {
            if (write) {
                std::memcpy(page, p.events.data() + at, kPage);
            }
            at += kPage;
        }
    }
    p.at = at;
}

void ApplyMappings(const EventHead& head, const u8* data) {
    const size_t count = head.extra / sizeof(Kernel::Memory::Mapping);
    std::vector<Kernel::Memory::Mapping> wanted(count);
    std::memcpy(wanted.data(), data, count * sizeof(Kernel::Memory::Mapping));
    const std::vector<Kernel::Memory::Mapping> now = Kernel::Memory::All();
    const auto same_range = [](const Kernel::Memory::Mapping& x, const Kernel::Memory::Mapping& y) {
        return x.address == y.address && x.size == y.size && x.reserved_only == y.reserved_only;
    };
    for (const Kernel::Memory::Mapping& m : now) { // gone (or cut differently): removed
        if (std::none_of(wanted.begin(), wanted.end(), [&](const auto& w) { return same_range(w, m); })) {
            Kernel::Memory::Remove(m.address, m.size);
        }
    }
    for (const Kernel::Memory::Mapping& w : wanted) {
        const auto old = std::find_if(now.begin(), now.end(), [&](const auto& m) { return same_range(w, m); });
        if (old == now.end()) {
            Kernel::Memory::Restore(w);
        } else if (old->prot != w.prot) {
            Kernel::Memory::Reprotect(w.address, w.size, w.prot);
        }
    }
}

[[noreturn]] void Fail(const char* what, const std::wstring& detail) {
    Runtime::Shutdown(3, "replay: %s %ls", what, detail.c_str());
}

// Mapping changes recorded just before a wait (or any event): made here, with the pages of the
// new mappings, so the walker finds its wait next (twelfth review, B1).
void TakeMappings(Player& p) {
    while (const EventHead* head = Peek(p)) {
        if (head->kind != kMappings) {
            return;
        }
        ApplyMappings(*head, p.events.data() + p.at + sizeof(EventHead));
        ApplyAndSkip(p);
    }
}

void Header(const std::wstring& folder, std::string* text) {
    std::vector<u8> bytes;
    if (!ReadWhole(folder + L"\\header.txt", &bytes)) {
        Fail("no header.txt in", folder);
    }
    text->assign(bytes.begin(), bytes.end());
}

// The value after "key: " in header.txt.
std::string Field(const std::string& text, const char* key) {
    const std::string wanted = std::string("\n") + key + ": ";
    const size_t at = ("\n" + text).find(wanted);
    if (at == std::string::npos) {
        return "";
    }
    const size_t from = at + wanted.size() - 1;
    const size_t end = text.find('\n', from);
    std::string value = text.substr(from, end == std::string::npos ? std::string::npos : end - from);
    while (!value.empty() && (value.back() == '\r' || value.back() == ' ')) {
        value.pop_back();
    }
    return value;
}

} // namespace

bool Recording() { return g_mode.load(std::memory_order_relaxed) == 1; }
bool Playing() { return g_mode.load(std::memory_order_relaxed) == 2; }

void Request(const std::wstring& folder, u32 frames) {
    if (Recording() || Playing() || g_requested.load(std::memory_order_relaxed)) {
        return;
    }
    std::lock_guard guard(g_request_lock);
    g_request_folder = folder;
    g_request_frames = std::max(1u, frames);
    g_requested.store(true, std::memory_order_release);
}

bool StartDue() {
    const Config::Settings& c = Config::Get();
    if (Recording() || Playing()) {
        return false;
    }
    const bool requested = g_requested.load(std::memory_order_acquire);
    if (!requested && (c.replay_record.empty() || g_started.load(std::memory_order_relaxed))) {
        return false;
    }
    const bool flip = g_flip_seen.exchange(false, std::memory_order_relaxed);
    return flip && (requested || Log::Milliseconds() >= 1000ull * c.replay_at) && Gpu::Renderer::CurrentFrame() > 2;
}

void Start() {
    Recorder& r = Rec();
    const Config::Settings& c = Config::Get();
    // The one asked for while running comes first; the one of the settings is taken once.
    const bool requested = g_requested.exchange(false, std::memory_order_acq_rel);
    u32 frames = std::max(1u, c.replay_frames);
    if (requested) {
        std::lock_guard guard(g_request_lock);
        r.folder = g_request_folder;
        frames = g_request_frames;
    } else {
        g_started.store(true);
        r.folder = Folder(c.replay_record);
    }
    // A recording taken before this one in the same run leaves nothing behind.
    r.events.file = nullptr;
    r.events.bytes = 0;
    r.events.failed = false;
    {
        std::lock_guard guard(r.taken_lock);
        r.taken.clear();
    }
    r.forced.clear();
    r.found.clear();
    r.slot_of.clear();
    r.copies.clear();
    r.last_end = 0;
    r.flips = 0;
    r.event_count = r.page_count = r.waits = 0;
    std::error_code error;
    std::filesystem::create_directories(r.folder, error);
    for (const wchar_t* name : {L"header.txt", L"events.bin", L"snapshot.bin", L"renderer.bin", L"mappings.bin",
                                L"pending.bin"}) { // an older recording's files never mix with this one's
        std::filesystem::remove(std::filesystem::path(r.folder) / name, error);
    }
    r.start_us = Microseconds();
    AddrSpace::SetTakenHook(&NoteTaken); // first: pages the renderer takes from here on count as written
    r.mapping_changes = Kernel::Memory::Changes();
    r.mappings = Kernel::Memory::All();
    r.ranges = GpuRanges(r.mappings);
    WriteFile(r.folder + L"\\mappings.bin", r.mappings.data(), r.mappings.size() * sizeof(Kernel::Memory::Mapping));

    // The pages written but not yet taken by the renderer: the replay marks them written again
    // once its card has its copy, so that its renderer finds them as this one will.
    WrittenPages(r);
    WriteFile(r.folder + L"\\pending.bin", r.found.data(), r.found.size() * 8);

    // The card-visible memory and the runtime area's committed pieces, as they are now. The game's
    // other threads go on meanwhile: what they write is in the first event's pages too.
    Writer snapshot;
    snapshot.file = _wfopen((r.folder + L"\\snapshot.bin").c_str(), L"wb");
    if (snapshot.file == nullptr) {
        LOG_ERROR(kLog, "cannot write %ls\\snapshot.bin: no recording", r.folder.c_str());
        AddrSpace::SetTakenHook(nullptr);
        return;
    }
    std::setvbuf(snapshot.file, nullptr, _IOFBF, 8u << 20);
    u64 pages = 0, zero = 0;
    const auto put_range = [&](u64 start, u64 end) {
        for (u64 page = start & ~(kPage - 1); page < end; page += kPage) {
            const bool is_zero = AllZero(reinterpret_cast<const u8*>(page));
            snapshot.Page(page);
            ++pages;
            zero += is_zero ? 1 : 0;
        }
    };
    for (const auto& [start, end] : r.ranges) {
        put_range(start, end);
    }
    const std::vector<std::pair<u64, u64>> runtime = RuntimeRegions();
    for (const auto& [start, end] : runtime) {
        put_range(start, end);
    }
    snapshot.Put(kEndTag);
    std::fclose(snapshot.file);

    std::vector<u8> state;
    std::string state_error;
    if (!Gpu::Renderer::SaveReplayState(&state, &state_error)) {
        LOG_ERROR(kLog, "the renderer's state could not be kept (%s): no recording", state_error.c_str());
        AddrSpace::SetTakenHook(nullptr);
        return;
    }
    WriteFile(r.folder + L"\\renderer.bin", state.data(), state.size());

    r.start_frame = Gpu::Renderer::CurrentFrame();
    r.frames = frames;
    if (c.replay_live_picture && (c.gpu_save == 0 || g_picture_restore)) { // the picture of the last frame, for the
                                                                             // proof (replay shows the same)
        if (!g_picture_restore) { // a mark's picture still pending: its old values stay the ones to put back
            g_picture_old_save = c.gpu_save;
            g_picture_old_frame_at = c.gpu_frame_at;
        }
        g_picture_frame = r.start_frame + r.frames - 1;
        g_picture_restore = true;
        Config::Apply(L"gpu_frame_at", L"0");
        Config::Apply(L"gpu_save", std::to_wstring(g_picture_frame));
    }
    const char* families[] = {"keyboard", "sony", "xbox"};
    std::string header = "Second Son Native replay recording\n";
    header += "format: " + std::to_string(kFormat) + "\n";
    header += "frame: " + std::to_string(r.start_frame) + "\n";
    header += "frames: " + std::to_string(r.frames) + "\n";
    header += "second: " + std::to_string(Log::Milliseconds() / 1000) + "\n";
    char gamma[32];
    std::snprintf(gamma, sizeof(gamma), "%.6f", VideoOut::OutputGamma());
    header += std::string("gamma: ") + gamma + "\n";
    header += std::string("icon_family: ") + families[static_cast<u32>(Host::Gamepad::IconFamily()) % 3] + "\n";
    // The command line in UTF-8 (a path with accents arrives whole in the replay; review N1).
    const std::wstring command = GetCommandLineW();
    std::string utf8(static_cast<size_t>(WideCharToMultiByte(CP_UTF8, 0, command.c_str(), -1, nullptr, 0, nullptr, nullptr)),
                     '\0');
    WideCharToMultiByte(CP_UTF8, 0, command.c_str(), -1, utf8.data(), static_cast<int>(utf8.size()), nullptr, nullptr);
    while (!utf8.empty() && utf8.back() == '\0') {
        utf8.pop_back();
    }
    header += "command: " + utf8 + "\n";
    WriteFile(r.folder + L"\\header.txt", header.data(), header.size());

    r.events.file = _wfopen((r.folder + L"\\events.bin").c_str(), L"wb");
    if (r.events.file == nullptr) {
        LOG_ERROR(kLog, "cannot write %ls\\events.bin: no recording", r.folder.c_str());
        AddrSpace::SetTakenHook(nullptr);
        return;
    }
    std::setvbuf(r.events.file, nullptr, _IOFBF, 8u << 20);
    r.last_end = 0;
    g_mode.store(1, std::memory_order_release);
    LOG_INFO(kLog, "recording from frame %llu (%u frames): snapshot of %llu pages (%llu of them zero, %llu MiB "
                   "written), %zu card-visible ranges, %zu runtime pieces, %zu pages not yet taken, renderer state "
                   "%zu KiB, in %.1f s",
             r.start_frame, r.frames, pages, zero, snapshot.bytes >> 20, r.ranges.size(), runtime.size(),
             r.found.size(), state.size() >> 10, static_cast<double>(Microseconds() - r.start_us) / 1e6);
}

void OnCallStart(bool compute) {
    if (Recording()) {
        Capture(kCallStart, 0, 0, compute ? 1 : 0, 0);
    }
}

void OnGraphics(const u32* draw_words, u32 draw_count, const u32* constant_words, u32 constant_count) {
    if (Recording()) {
        Capture(kGraphics, reinterpret_cast<u64>(draw_words), reinterpret_cast<u64>(constant_words), draw_count,
                constant_count);
    }
}

void OnCompute(u32 pipe, const u32* words, u32 count) {
    if (Recording()) {
        Capture(kCompute, reinterpret_cast<u64>(words), 0, count, pipe);
    }
}

void OnSubmitsDone() {
    if (Recording()) {
        Capture(kSubmitsDone, 0, 0, 0, 0);
    }
}

void OnPictureRelease(u64 address, u64 bytes) {
    if (Recording()) {
        Capture(kPictureRelease, address, bytes, 0, 0);
    }
}

void OnEventEnd() {
    if (Recording()) {
        Recorder& r = Rec();
        r.last_end = Microseconds();
        if (r.flips >= r.frames) {
            Finish();
        }
    }
}

void OnFlip() {
    g_flip_seen.store(true, std::memory_order_relaxed);
    if (g_picture_restore && !Playing() &&
        Gpu::Renderer::CurrentFrame() > g_picture_frame + std::max(1u, Config::Get().gpu_save_burst)) {
        g_picture_restore = false; // the proof picture is saved: the frame's end goes ahead again
        Config::Apply(L"gpu_save", std::to_wstring(g_picture_old_save));
        Config::Apply(L"gpu_frame_at", std::to_wstring(g_picture_old_frame_at));
        LOG_INFO(kLog, "the recording's picture of frame %llu is saved: gpu_save back to %u", g_picture_frame,
                 g_picture_old_save);
    }
    if (Recording()) {
        ++Rec().flips;
    } else if (Playing()) {
        Player& p = Play_();
        const u64 now = Microseconds();
        if (p.frame_start_us != 0) {
            p.frames.push_back({now - p.frame_start_us, p.inside_us});
        }
        p.frame_start_us = now;
        p.inside_us = 0;
    }
}

void NotePortWrite(u64 address, u64 bytes) {
    if (!Recording() || bytes == 0) {
        return;
    }
    Recorder& r = Rec();
    std::lock_guard guard(r.taken_lock);
    for (u64 page = address & ~(kPage - 1); page < address + bytes; page += kPage) {
        r.forced.push_back(page);
    }
}

void BeforeWaitTest(u64 address, bool first) {
    if (!Playing()) {
        return;
    }
    Player& p = Play_();
    if (first) {
        TakeMappings(p);
    }
    const EventHead* head = Peek(p);
    if (head == nullptr || head->kind != kWait || head->a != address) {
        if (first) {
            ++p.diverged;
        }
        return;
    }
    if (first) {
        p.wait_applied = false;
        p.wait_first_us = Microseconds();
    }
    if (p.wait_applied) {
        return;
    }
    // Met at once live: the bytes before the first test. Met after waiting, or given up: after
    // about as long as it waited live, inside the walker's waiting loop.
    if ((head->c == 0 && first) || ((head->c == 1 || head->c == 2) && !first && Microseconds() - p.wait_first_us >= head->b)) {
        const size_t at = p.at;
        ApplyAndSkip(p);
        p.at = at; // the event stays the next one until AfterWait
        p.wait_applied = true;
    }
}

void AfterWait(u64 address, u32 outcome, u64 waited_us) {
    if (Recording()) {
        ++Rec().waits;
        Capture(kWait, address, waited_us, outcome, 0);
        return;
    }
    if (!Playing()) {
        return;
    }
    Player& p = Play_();
    TakeMappings(p);
    const EventHead* head = Peek(p);
    if (head == nullptr || head->kind != kWait || head->a != address) {
        return; // counted as diverged before
    }
    ++p.waits;
    p.waits_other_way += head->c != outcome ? 1 : 0;
    if (p.wait_applied) { // move past it without writing its pages again
        size_t at = p.at + sizeof(EventHead) + head->extra;
        for (u32 n = 0; n < head->pages; ++n) {
            u64 tag = 0;
            std::memcpy(&tag, p.events.data() + at, 8);
            at += 8 + ((tag & kZeroPage) != 0 ? 0 : kPage);
        }
        p.at = at;
    } else {
        ApplyAndSkip(p);
    }
    p.wait_applied = false;
}

void Play() {
    const Config::Settings& c = Config::Get();
    const std::wstring folder = Folder(c.replay);
    std::string header;
    Header(folder, &header);
    if (Field(header, "complete") != "1") {
        Fail("the recording was not finished (no \"complete: 1\" in its header):", folder);
    }
    if (Field(header, "format") != std::to_string(kFormat)) {
        Fail("the recording is of another format:", folder);
    }
    LOG_INFO(kLog, "playing %ls: frame %s, %s frames, recorded at second %s", folder.c_str(),
             Field(header, "frame").c_str(), Field(header, "frames").c_str(), Field(header, "second").c_str());

    // The game's mappings, at their addresses.
    std::vector<u8> bytes;
    if (!ReadWhole(folder + L"\\mappings.bin", &bytes)) {
        Fail("no mappings.bin in", folder);
    }
    const size_t count = bytes.size() / sizeof(Kernel::Memory::Mapping);
    std::vector<Kernel::Memory::Mapping> mappings(count);
    std::memcpy(mappings.data(), bytes.data(), count * sizeof(Kernel::Memory::Mapping));
    for (const Kernel::Memory::Mapping& m : mappings) {
        if (!Kernel::Memory::Restore(m)) {
            Fail("a mapping could not be made again at its address");
        }
    }

    // The memory: card-visible pages and the runtime area's pieces (committed here if this run did
    // not commit them itself).
    std::vector<u8> snapshot;
    if (!ReadWhole(folder + L"\\snapshot.bin", &snapshot)) {
        Fail("no snapshot.bin in", folder);
    }
    u64 pages = 0;
    for (size_t at = 0;;) {
        u64 tag = 0;
        if (snapshot.size() - at < sizeof(tag)) {
            Fail("snapshot.bin has no end tag in", folder);
        }
        std::memcpy(&tag, snapshot.data() + at, sizeof(tag));
        at += sizeof(tag);
        if (tag == kEndTag) {
            break;
        }
        const bool zero = (tag & kZeroPage) != 0;
        const size_t payload = zero ? 0 : kPage;
        if (snapshot.size() - at < payload) {
            Fail("snapshot.bin has a cut-short page in", folder);
        }
        const u8* source = snapshot.data() + at;
        at += payload;
        const u64 page = tag & ~kZeroPage;
        if (page >= AddrSpace::kRuntimeBase && page < AddrSpace::kRuntimeBase + AddrSpace::kRuntimeSize) {
            MEMORY_BASIC_INFORMATION info{};
            VirtualQuery(reinterpret_cast<const void*>(page), &info, sizeof(info));
            if (info.State != MEM_COMMIT) {
                const u64 block = page & ~(AddrSpace::kPageSize - 1);
                if (!AddrSpace::IsReserved(block, AddrSpace::kPageSize)) {
                    AddrSpace::Reserve(block, AddrSpace::kPageSize, AddrSpace::kPageSize, true);
                }
                if (!AddrSpace::Commit(page, kPage, AddrSpace::kRead | AddrSpace::kWrite)) {
                    Fail("a page of the runtime area could not be made again");
                }
            } else {
                continue; // this run's own runtime objects stay
            }
        }
        if (zero) {
            std::memset(reinterpret_cast<void*>(page), 0, kPage);
        } else {
            std::memcpy(reinterpret_cast<void*>(page), source, kPage);
        }
        ++pages;
    }
    snapshot.clear();
    snapshot.shrink_to_fit();

    // Settings the game read at its start, and the hands of the button pictures.
    if (const std::string gamma = Field(header, "gamma"); c.video_gamma_override == 0.0f && !gamma.empty()) {
        Config::Apply(L"video_gamma_override", std::wstring(gamma.begin(), gamma.end()));
    }
    if (c.icon_family.empty() && !Field(header, "icon_family").empty()) {
        const std::string family = Field(header, "icon_family");
        Config::Apply(L"icon_family", std::wstring(family.begin(), family.end()));
    }
    const u64 first_frame = std::stoull("0" + Field(header, "frame"));
    const u32 frames = static_cast<u32>(std::stoul("0" + Field(header, "frames")));
    if (c.replay_picture) {
        Config::Apply(L"gpu_frame_at", L"0");
        Config::Apply(L"gpu_save", std::to_wstring(first_frame + frames - 1));
    }

    // The renderer: started, the card's copy of the memory made, its own state put back.
    if (!ReadWhole(folder + L"\\renderer.bin", &bytes)) {
        Fail("no renderer.bin in", folder);
    }
    std::string error;
    if (!Gpu::Renderer::LoadReplayState(bytes.data(), bytes.size(), &error)) {
        Fail(error.c_str());
    }
    // The pages written live but not yet taken by the renderer: written again (the same bytes).
    if (ReadWhole(folder + L"\\pending.bin", &bytes)) {
        for (size_t at = 0; at + 8 <= bytes.size(); at += 8) {
            u64 page = 0;
            std::memcpy(&page, bytes.data() + at, 8);
            volatile u64* word = reinterpret_cast<volatile u64*>(page);
            *word = *word;
        }
    }

    Player& p = Play_();
    if (!ReadWhole(folder + L"\\events.bin", &p.events)) {
        Fail("no events.bin in", folder);
    }
    LOG_INFO(kLog, "memory and renderer put back (%llu pages); %zu MiB of events", pages, p.events.size() >> 20);
    g_mode.store(2, std::memory_order_release);

    const u64 started = Microseconds();
    u64 last_end = 0, gap_total = 0;
    while (const EventHead* head = Peek(p)) {
        if (head->kind == kMappings) {
            TakeMappings(p);
            continue;
        }
        if (head->kind == kPictureRelease) {
            Gpu::NotePictureRelease(head->a, head->b); // the next submission applies it as it did live
            ApplyAndSkip(p);
            continue;
        }
        if (head->kind == kWait) { // the walker did not reach this wait: its bytes now
            ++p.diverged;
            ApplyAndSkip(p);
            continue;
        }
        if (c.replay_gaps && last_end != 0) { // the time the game spent before this call
            const u64 until = last_end + head->gap_us;
            for (u64 now = Microseconds(); now < until; now = Microseconds()) {
                if (until - now > 2000) {
                    Sleep(1);
                } else {
                    YieldProcessor();
                }
            }
            gap_total += head->gap_us;
        }
        const EventHead event = *head;
        ApplyAndSkip(p);
        const u64 call_start = Microseconds();
        switch (event.kind) {
        case kCallStart:
            Gpu::CallStarts(event.c != 0);
            break;
        case kGraphics:
            Gpu::SubmitGraphics(reinterpret_cast<const u32*>(event.a), event.c, reinterpret_cast<const u32*>(event.b),
                                event.d);
            break;
        case kCompute:
            Gpu::SubmitCompute(event.d, reinterpret_cast<const u32*>(event.a), event.c);
            break;
        case kSubmitsDone:
            Gpu::SubmitsDone();
            break;
        default:
            Fail("an event of an unknown kind");
        }
        last_end = Microseconds();
        p.inside_us += last_end - call_start;
    }
    const double seconds = static_cast<double>(Microseconds() - started) / 1e6;
    g_mode.store(0, std::memory_order_release);

    // The frames after the first few (pipelines and textures made in the background).
    const size_t skip = std::min<size_t>(c.replay_warmup, p.frames.size());
    double frame_ms = 0, inside_ms = 0, worst_ms = 0;
    for (size_t i = skip; i < p.frames.size(); ++i) {
        frame_ms += p.frames[i].first / 1000.0;
        inside_ms += p.frames[i].second / 1000.0;
        worst_ms = std::max(worst_ms, p.frames[i].first / 1000.0);
    }
    const size_t measured = p.frames.size() - skip;
    if (measured != 0) {
        frame_ms /= static_cast<double>(measured);
        inside_ms /= static_cast<double>(measured);
    }
    LOG_INFO(kLog, "replay: %zu frames shown in %.2f s; frames %zu..%zu: frame %.3f ms (slowest %.2f), the walker "
                   "%.3f ms inside the game's calls; the game's own time replayed %.1f ms in all; waits %llu (%llu "
                   "ended another way), events not met where expected %llu",
             p.frames.size(), seconds, skip + 1, p.frames.size(), frame_ms, worst_ms, inside_ms,
             static_cast<double>(gap_total) / 1000.0, p.waits, p.waits_other_way, p.diverged);
    std::printf("replay: frame %.3f ms, walker %.3f ms (frames %zu..%zu of %zu), waits %llu, ended another way %llu, "
                "not met where expected %llu\n",
                frame_ms, inside_ms, skip + 1, p.frames.size(), p.frames.size(), p.waits, p.waits_other_way, p.diverged);
    std::fflush(stdout);
    Sleep(1500); // the picture of the last frame is written by a thread of its own
    Runtime::Shutdown(p.diverged == 0 ? 0 : 4, "replay done");
}

} // namespace Replay
