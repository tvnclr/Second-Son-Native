// SPDX-License-Identifier: GPL-3.0-or-later
// libScePlayGo: lets a game start before it is completely installed. The package is divided into
// numbered chunks; the game asks where each chunk currently is (not downloaded, on the slow disc,
// on the hard drive) and how the installation is going.
//
// This implementation describes a game that is completely installed on the hard drive: every chunk
// is "local, fast", every progress is complete, nothing is left to do. The number of chunks and
// their sizes are read from the game's own sce_sys\playgo-chunk.dat.
#include <windows.h>

#include <cstring>
#include <mutex>
#include <string>
#include <vector>

#include "base/log.h"
#include "base/types.h"
#include "core/runtime.h"
#include "hle/hle.h"
#include "libs/syslib_util.h"

namespace {

constexpr char kChannel[] = "lib.playgo";

// Error codes of the library (facility 0x80B2).
constexpr s32 kErrInvalidArgument = static_cast<s32>(0x80B20004);
constexpr s32 kErrNotInitialized = static_cast<s32>(0x80B20005);
constexpr s32 kErrAlreadyInitialized = static_cast<s32>(0x80B20006);
constexpr s32 kErrBadHandle = static_cast<s32>(0x80B20009);
constexpr s32 kErrBadPointer = static_cast<s32>(0x80B2000A);
constexpr s32 kErrBadSize = static_cast<s32>(0x80B2000B);
constexpr s32 kErrBadChunkId = static_cast<s32>(0x80B2000C);

constexpr u32 kHandle = 1;                // the only handle the library hands out
constexpr u32 kMinInitBuffer = 0x200000;  // work memory the PS4 requires from the game
constexpr s8 kLocusNotDownloaded = 0;
constexpr s8 kLocusLocalSlow = 2;         // on the disc
constexpr s8 kLocusLocalFast = 3;         // on the hard drive
constexpr u32 kMaxChunks = 1000;          // the format's limit

struct InitParams {
    const void* buffer;
    u32 buffer_size;
    u32 reserved;
};
static_assert(sizeof(InitParams) == 16);

struct ToDo {
    u16 chunk_id;
    s8 locus; // where the game wants the chunk to be
    s8 reserved;
};
static_assert(sizeof(ToDo) == 4);

struct Progress {
    u64 progress_size; // bytes installed
    u64 total_size;
};
static_assert(sizeof(Progress) == 16);

// --- sce_sys\playgo-chunk.dat -------------------------------------------------------------------
// Little-endian file. Header: magic "plgo" at 0, chunk count (u16) at 0x0A, then at 0xC0 a table of
// {offset, length} pairs locating the sections. The sections used here:
//   chunk attributes  one 32-byte entry per chunk: sub-chunk count (u16) at +14, offset of the
//                     chunk's list inside the "chunk sub-chunks" section (u32) at +24
//   chunk sub-chunks  u16 sub-chunk numbers
//   sub-chunk attrs   one 16-byte entry per sub-chunk: size in the low 48 bits of the u64 at +8
constexpr u32 kFileMagic = 0x6F676C70; // "plgo"
constexpr u64 kHeaderSize = 0x100;
constexpr u64 kOffChunkCount = 0x0A;
constexpr u64 kOffSectionTable = 0xC0;
constexpr int kSectionChunkAttrs = 0;
constexpr int kSectionChunkSubChunks = 1;
constexpr int kSectionSubChunkAttrs = 3;
constexpr u64 kChunkAttrSize = 32;
constexpr u64 kSubChunkAttrSize = 16;

template <typename T>
T ReadAt(const std::vector<u8>& data, u64 offset) {
    T value{};
    if (offset + sizeof(T) <= data.size()) {
        std::memcpy(&value, data.data() + offset, sizeof(T));
    }
    return value;
}

bool ReadWholeFile(const std::wstring& path, std::vector<u8>* out) {
    const HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                                    OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        return false;
    }
    LARGE_INTEGER size{};
    bool ok = GetFileSizeEx(file, &size) && size.QuadPart > 0 && size.QuadPart <= 16 * 1024 * 1024;
    if (ok) {
        out->resize(static_cast<size_t>(size.QuadPart));
        DWORD got = 0;
        ok = ReadFile(file, out->data(), static_cast<DWORD>(out->size()), &got, nullptr) &&
             got == out->size();
    }
    CloseHandle(file);
    return ok;
}

// Size in bytes of every chunk, index = chunk id. Returns false when the data is not a chunk file.
bool ParseChunkFile(const std::vector<u8>& data, std::vector<u64>* sizes) {
    if (data.size() < kHeaderSize || ReadAt<u32>(data, 0) != kFileMagic) {
        return false;
    }
    const u32 chunk_count = ReadAt<u16>(data, kOffChunkCount);
    if (chunk_count == 0 || chunk_count > kMaxChunks) {
        return false;
    }
    struct Section {
        u64 offset, length;
    };
    const auto section = [&](int index) {
        return Section{ReadAt<u32>(data, kOffSectionTable + 8 * index),
                       ReadAt<u32>(data, kOffSectionTable + 8 * index + 4)};
    };
    const Section attrs = section(kSectionChunkAttrs);
    const Section lists = section(kSectionChunkSubChunks);
    const Section sub_attrs = section(kSectionSubChunkAttrs);
    if (attrs.offset + attrs.length > data.size() || lists.offset + lists.length > data.size() ||
        sub_attrs.offset + sub_attrs.length > data.size() ||
        attrs.length < chunk_count * kChunkAttrSize) {
        return false;
    }
    sizes->assign(chunk_count, 0);
    for (u32 chunk = 0; chunk < chunk_count; ++chunk) {
        const u64 entry = attrs.offset + chunk * kChunkAttrSize;
        const u32 sub_count = ReadAt<u16>(data, entry + 14);
        const u64 list = ReadAt<u32>(data, entry + 24);
        for (u32 i = 0; i < sub_count; ++i) {
            if (list + 2 * (i + 1) > lists.length) {
                return false;
            }
            const u64 sub = ReadAt<u16>(data, lists.offset + list + 2 * i);
            if ((sub + 1) * kSubChunkAttrSize > sub_attrs.length) {
                return false;
            }
            const u64 raw = ReadAt<u64>(data, sub_attrs.offset + sub * kSubChunkAttrSize + 8);
            (*sizes)[chunk] += raw & 0xFFFF'FFFF'FFFFull;
        }
    }
    return true;
}

// --- state --------------------------------------------------------------------------------------
std::mutex g_mutex;
bool g_initialized = false;
bool g_open = false;
bool g_chunk_file_known = false; // false: chunk file missing; any chunk id is then accepted
std::vector<u64> g_chunk_sizes;

// Loads the chunk table from the update's copy of the file, else from the base game's.
void LoadChunkTable() {
    g_chunk_sizes.clear();
    g_chunk_file_known = false;
    const Config::Settings& cfg = Config::Get();
    for (const std::wstring* dir : {&cfg.game_patch_dir, &cfg.game_base_dir}) {
        if (dir->empty()) {
            continue;
        }
        std::vector<u8> data;
        if (!ReadWholeFile(*dir + L"\\sce_sys\\playgo-chunk.dat", &data)) {
            continue;
        }
        if (ParseChunkFile(data, &g_chunk_sizes)) {
            g_chunk_file_known = true;
            u64 total = 0;
            for (u64 s : g_chunk_sizes) {
                total += s;
            }
            LOG_INFO(kChannel, "playgo-chunk.dat: %u chunks, %llu MiB in total, all reported as installed",
                     static_cast<u32>(g_chunk_sizes.size()),
                     static_cast<unsigned long long>(total >> 20));
            return;
        }
        LOG_WARN(kChannel, "playgo-chunk.dat found but not understood (%llu bytes)",
                 static_cast<unsigned long long>(data.size()));
    }
    LOG_WARN(kChannel, "no usable sce_sys\\playgo-chunk.dat: every chunk id is accepted as "
                       "installed, sizes are reported as 0");
}

bool ChunkExists(u16 id) {
    return g_chunk_file_known ? id < g_chunk_sizes.size() : id < kMaxChunks;
}

// Common checks of the calls that take a handle. Returns 0 or the error code. Lock held.
s32 CheckHandle(const char* function, u32 handle) {
    if (!g_initialized) {
        LOG_WARN(kChannel, "%s: library not initialised", function);
        return kErrNotInitialized;
    }
    if (handle != kHandle || !g_open) {
        LOG_WARN(kChannel, "%s: bad handle %u", function, handle);
        return kErrBadHandle;
    }
    return 0;
}

// scePlayGoInitialize: starts the library with work memory supplied by the game (at least 2 MiB;
// not used here).
PS4_ABI s32 scePlayGoInitialize(const InitParams* params) {
    std::lock_guard lock(g_mutex);
    if (!params || !params->buffer) {
        LOG_WARN(kChannel, "scePlayGoInitialize: null parameter or buffer");
        return kErrBadPointer;
    }
    if (params->buffer_size < kMinInitBuffer) {
        LOG_WARN(kChannel, "scePlayGoInitialize: buffer of 0x%x bytes is too small",
                 params->buffer_size);
        return kErrBadSize;
    }
    if (g_initialized) {
        LOG_WARN(kChannel, "scePlayGoInitialize: already initialised");
        return kErrAlreadyInitialized;
    }
    LOG_INFO(kChannel, "scePlayGoInitialize(buffer=%p, size=0x%x)", params->buffer,
             params->buffer_size);
    LoadChunkTable();
    g_initialized = true;
    g_open = false;
    return 0;
}
HLE_FUNCTION("libScePlayGo", "scePlayGoInitialize", scePlayGoInitialize);

// scePlayGoTerminate: stops the library.
PS4_ABI s32 scePlayGoTerminate() {
    std::lock_guard lock(g_mutex);
    if (!g_initialized) {
        LOG_WARN(kChannel, "scePlayGoTerminate: library not initialised");
        return kErrNotInitialized;
    }
    LOG_INFO(kChannel, "scePlayGoTerminate()");
    g_initialized = false;
    g_open = false;
    return 0;
}
HLE_FUNCTION("libScePlayGo", "scePlayGoTerminate", scePlayGoTerminate);

// scePlayGoOpen: opens the game's own package and returns its handle. `param` must be null.
PS4_ABI s32 scePlayGoOpen(u32* out_handle, const void* param) {
    std::lock_guard lock(g_mutex);
    if (!out_handle) {
        LOG_WARN(kChannel, "scePlayGoOpen: null output pointer");
        return kErrBadPointer;
    }
    if (param) {
        LOG_WARN(kChannel, "scePlayGoOpen: non-null parameter");
        return kErrInvalidArgument;
    }
    if (!g_initialized) {
        LOG_WARN(kChannel, "scePlayGoOpen: library not initialised");
        return kErrNotInitialized;
    }
    g_open = true;
    *out_handle = kHandle;
    LOG_INFO(kChannel, "scePlayGoOpen() -> handle %u", kHandle);
    return 0;
}
HLE_FUNCTION("libScePlayGo", "scePlayGoOpen", scePlayGoOpen);

// scePlayGoClose: closes the handle.
PS4_ABI s32 scePlayGoClose(u32 handle) {
    std::lock_guard lock(g_mutex);
    if (const s32 err = CheckHandle("scePlayGoClose", handle)) {
        return err;
    }
    LOG_INFO(kChannel, "scePlayGoClose(handle=%u)", handle);
    g_open = false;
    return 0;
}
HLE_FUNCTION("libScePlayGo", "scePlayGoClose", scePlayGoClose);

// scePlayGoGetLocus: where each of the listed chunks is right now. Always the hard drive.
PS4_ABI s32 scePlayGoGetLocus(u32 handle, const u16* chunk_ids, u32 count, s8* out_loci) {
    std::lock_guard lock(g_mutex);
    if (const s32 err = CheckHandle("scePlayGoGetLocus", handle)) {
        return err;
    }
    if (!chunk_ids || !out_loci) {
        LOG_WARN(kChannel, "scePlayGoGetLocus: null pointer");
        return kErrBadPointer;
    }
    if (count == 0) {
        LOG_WARN(kChannel, "scePlayGoGetLocus: no entries");
        return kErrBadSize;
    }
    for (u32 i = 0; i < count; ++i) {
        if (!ChunkExists(chunk_ids[i])) {
            out_loci[i] = kLocusNotDownloaded;
            LOG_WARN(kChannel, "scePlayGoGetLocus: chunk %u does not exist", chunk_ids[i]);
            return kErrBadChunkId;
        }
        out_loci[i] = kLocusLocalFast;
    }
    SYSLIB_CALL(kChannel, "scePlayGoGetLocus(%u chunks, first %u) -> all on the hard drive", count,
                chunk_ids[0]);
    return 0;
}
HLE_FUNCTION("libScePlayGo", "scePlayGoGetLocus", scePlayGoGetLocus);

// scePlayGoGetProgress: installed and total bytes of the listed chunks together. Always complete.
PS4_ABI s32 scePlayGoGetProgress(u32 handle, const u16* chunk_ids, u32 count, Progress* out) {
    std::lock_guard lock(g_mutex);
    if (const s32 err = CheckHandle("scePlayGoGetProgress", handle)) {
        return err;
    }
    if (!chunk_ids || !out) {
        LOG_WARN(kChannel, "scePlayGoGetProgress: null pointer");
        return kErrBadPointer;
    }
    if (count == 0) {
        LOG_WARN(kChannel, "scePlayGoGetProgress: no entries");
        return kErrBadSize;
    }
    out->progress_size = 0;
    out->total_size = 0;
    u64 total = 0;
    for (u32 i = 0; i < count; ++i) {
        if (!ChunkExists(chunk_ids[i])) {
            LOG_WARN(kChannel, "scePlayGoGetProgress: chunk %u does not exist", chunk_ids[i]);
            return kErrBadChunkId;
        }
        if (chunk_ids[i] < g_chunk_sizes.size()) {
            total += g_chunk_sizes[chunk_ids[i]];
        }
    }
    out->progress_size = total;
    out->total_size = total;
    SYSLIB_CALL(kChannel, "scePlayGoGetProgress(%u chunks, first %u) -> %llu of %llu bytes", count,
                chunk_ids[0], static_cast<unsigned long long>(total),
                static_cast<unsigned long long>(total));
    return 0;
}
HLE_FUNCTION("libScePlayGo", "scePlayGoGetProgress", scePlayGoGetProgress);

// scePlayGoGetEta: seconds until the listed chunks are installed. Always 0.
PS4_ABI s32 scePlayGoGetEta(u32 handle, const u16* chunk_ids, u32 count, s64* out_eta) {
    std::lock_guard lock(g_mutex);
    if (const s32 err = CheckHandle("scePlayGoGetEta", handle)) {
        return err;
    }
    if (!chunk_ids || !out_eta) {
        LOG_WARN(kChannel, "scePlayGoGetEta: null pointer");
        return kErrBadPointer;
    }
    if (count == 0) {
        LOG_WARN(kChannel, "scePlayGoGetEta: no entries");
        return kErrBadSize;
    }
    *out_eta = 0;
    SYSLIB_CALL(kChannel, "scePlayGoGetEta(%u chunks) -> 0 s", count);
    return 0;
}
HLE_FUNCTION("libScePlayGo", "scePlayGoGetEta", scePlayGoGetEta);

// scePlayGoSetToDoList: the game's wish list of chunks to install first. Everything is installed
// already, so the list is only checked.
PS4_ABI s32 scePlayGoSetToDoList(u32 handle, const ToDo* list, u32 count) {
    std::lock_guard lock(g_mutex);
    if (const s32 err = CheckHandle("scePlayGoSetToDoList", handle)) {
        return err;
    }
    if (!list) {
        LOG_WARN(kChannel, "scePlayGoSetToDoList: null list");
        return kErrBadPointer;
    }
    if (count == 0) {
        LOG_WARN(kChannel, "scePlayGoSetToDoList: no entries");
        return kErrBadSize;
    }
    for (u32 i = 0; i < count; ++i) {
        if (!ChunkExists(list[i].chunk_id)) {
            LOG_WARN(kChannel, "scePlayGoSetToDoList: chunk %u does not exist", list[i].chunk_id);
            return kErrBadChunkId;
        }
        if (list[i].locus != kLocusNotDownloaded && list[i].locus != kLocusLocalSlow &&
            list[i].locus != kLocusLocalFast) {
            LOG_WARN(kChannel, "scePlayGoSetToDoList: entry %u asks for unknown locus %d", i,
                     list[i].locus);
        }
    }
    SYSLIB_CALL(kChannel, "scePlayGoSetToDoList(%u entries): nothing to install", count);
    return 0;
}
HLE_FUNCTION("libScePlayGo", "scePlayGoSetToDoList", scePlayGoSetToDoList);

// scePlayGoGetToDoList: what is still waiting to be installed. Always an empty list. The entry
// count is written (as 0) even when the call fails on its other arguments, so that a caller that
// ignores the result never reads an uninitialised count.
PS4_ABI s32 scePlayGoGetToDoList(u32 handle, ToDo* out_list, u32 capacity, u32* out_count) {
    std::lock_guard lock(g_mutex);
    if (out_count) {
        *out_count = 0;
    }
    if (const s32 err = CheckHandle("scePlayGoGetToDoList", handle)) {
        return err;
    }
    if (!out_list || !out_count) {
        LOG_WARN(kChannel, "scePlayGoGetToDoList: null pointer");
        return kErrBadPointer;
    }
    if (capacity == 0) {
        LOG_WARN(kChannel, "scePlayGoGetToDoList: no room for entries");
        return kErrBadSize;
    }
    SYSLIB_CALL(kChannel, "scePlayGoGetToDoList(capacity=%u) -> empty", capacity);
    return 0;
}
HLE_FUNCTION("libScePlayGo", "scePlayGoGetToDoList", scePlayGoGetToDoList);

// scePlayGoSetLanguageMask: which languages' chunks the game wants (bit 63 - language number).
// Only logged: every chunk is installed whatever its language.
PS4_ABI s32 scePlayGoSetLanguageMask(u32 handle, u64 language_mask) {
    std::lock_guard lock(g_mutex);
    if (const s32 err = CheckHandle("scePlayGoSetLanguageMask", handle)) {
        return err;
    }
    SYSLIB_CALL(kChannel, "scePlayGoSetLanguageMask(0x%016llx)",
                static_cast<unsigned long long>(language_mask));
    return 0;
}
HLE_FUNCTION("libScePlayGo", "scePlayGoSetLanguageMask", scePlayGoSetLanguageMask);

} // namespace
