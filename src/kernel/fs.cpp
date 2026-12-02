// SPDX-License-Identifier: GPL-3.0-or-later
// File descriptors and the PS4's file functions (libkernel). Where a PS4 path lives on this
// machine is decided by kernel/vfs.cpp; this file opens, reads, writes and lists what it found.
//
// Reading is the part the game leans on: its I/O library (libSceFios2) keeps the data archives
// open, several GB each, and reads them with sceKernelPread from several threads at once. Files
// are therefore opened for overlapped I/O, where every read carries its own 64-bit offset and
// Windows runs reads on one handle in parallel. The descriptor's own position (read, write,
// lseek) is kept here, behind a small lock.
#include "kernel/vfs.h"

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>
#include <new>
#include <shared_mutex>
#include <string>
#include <unordered_set>
#include <vector>

#include <windows.h>

#include <intrin.h>

#include <bcrypt.h>

#include "base/log.h"
#include "core/addrspace.h"
#include "core/guest_thread.h"
#include "core/runtime.h"
#include "hle/hle.h"
#include "kernel/errors.h"

namespace Kernel::Fs {
namespace {

constexpr const char* kLog = "kernel.fs";
constexpr const char* kTimelineLog = "fs.timeline";
std::atomic<u64> g_next_timeline_id{1};

// More than the game ever holds open; a runaway loop hits this instead of exhausting Windows.
constexpr s32 kMaxDescriptors = 4096;

constexpr DWORD kShareAll = FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE;

// Windows FILETIME of 1970-01-01, the PS4's time origin.
constexpr u64 kUnixEpochFileTime = 116444736000000000ull;

struct FileTimeline {
    std::mutex mutex; // pread can complete on multiple threads at once
    u64 reads = 0;
    u64 bytes = 0;
    u64 lowest_offset = 0;
    u64 highest_offset = 0; // inclusive
    u64 id = 0;
    u64 opened_at = 0;
    s32 fd = -1;
    bool closed = false;

    void RecordRead(u64 offset, u64 size, const void* buffer = nullptr) {
        const u64 us = size > 0 ? Log::Microseconds() : 0;
        std::scoped_lock lock{mutex};
        ++reads;
        if (size > 0) {
            const u64 last = offset + size - 1;
            lowest_offset = bytes == 0 ? offset : std::min(lowest_offset, offset);
            highest_offset = std::max(highest_offset, last);
            bytes += size;
            LOG_INFO(kTimelineLog, "read_done us=%llu fd=%d id=%llu offset=%llu bytes=%llu dst=%p",
                     us, fd, id, offset, size, buffer);
        }
    }
};

struct OpenFile {
    Vfs::Kind kind = Vfs::Kind::File;
    Vfs::Device device = Vfs::Device::None;
    Vfs::Layout layout = Vfs::Layout::Ufs;
    bool read_only_mount = false;
    bool can_read = false;
    bool can_write = false;
    bool append = false;
    u32 mount_id = 0;
    std::string guest;                   // normalised PS4 path
    std::wstring host;                   // Windows path (files and directories)
    HANDLE handle = INVALID_HANDLE_VALUE; // files only
    std::unique_ptr<FileTimeline> timeline;

    std::mutex mutex;         // guards everything below
    s64 position = 0;         // where read and write continue
    bool dir_loaded = false;
    std::vector<u8> dir_data; // directory records in the PS4's layout
    s64 dir_size = 0;         // the size the PS4 reports for the directory

    OpenFile() = default;
    OpenFile(const OpenFile&) = delete;
    OpenFile& operator=(const OpenFile&) = delete;
    ~OpenFile() {
        if (handle != INVALID_HANDLE_VALUE) {
            CloseHandle(handle);
        }
        // Reads retain this file after Close removes the descriptor. The last owner can report
        // their final totals without blocking Close or confusing a reused descriptor with this one.
        if (timeline && timeline->closed) {
            LOG_INFO(kTimelineLog,
                     "close fd=%d id=%llu path=\"%s\" reads=%llu bytes=%llu lowest_offset=%llu highest_offset=%llu",
                     timeline->fd, static_cast<unsigned long long>(timeline->id), guest.c_str(),
                     static_cast<unsigned long long>(timeline->reads),
                     static_cast<unsigned long long>(timeline->bytes),
                     static_cast<unsigned long long>(timeline->lowest_offset),
                     static_cast<unsigned long long>(timeline->highest_offset));
        }
    }
};

using FilePtr = std::shared_ptr<OpenFile>;

// Descriptor number -> open file. A reader copies the shared pointer under a shared lock, so a
// descriptor closed by one thread stays valid for a read another thread has already started.
class Table {
public:
    Table() {
        slots_.resize(3);
        const Vfs::Device standard[3] = {Vfs::Device::Stdin, Vfs::Device::Stdout,
                                         Vfs::Device::Stderr};
        const char* names[3] = {"/dev/stdin", "/dev/stdout", "/dev/stderr"};
        for (int i = 0; i < 3; ++i) {
            auto f = std::make_shared<OpenFile>();
            f->kind = Vfs::Kind::Device;
            f->device = standard[i];
            f->guest = names[i];
            f->can_read = i == 0;
            f->can_write = i != 0;
            slots_[i] = std::move(f);
        }
    }

    // Stores the file under the lowest free number from 3 up. Returns it, or -EMFILE.
    s32 Add(FilePtr file) {
        std::unique_lock lock{mutex_};
        for (size_t i = 3; i < slots_.size(); ++i) {
            if (!slots_[i]) {
                PrepareTimeline(*file, static_cast<s32>(i));
                slots_[i] = std::move(file);
                return static_cast<s32>(i);
            }
        }
        if (slots_.size() >= static_cast<size_t>(kMaxDescriptors)) {
            return -kEMFILE;
        }
        const s32 fd = static_cast<s32>(slots_.size());
        PrepareTimeline(*file, fd);
        slots_.push_back(std::move(file));
        return fd;
    }

    FilePtr Get(s32 fd) {
        std::shared_lock lock{mutex_};
        if (fd < 0 || static_cast<size_t>(fd) >= slots_.size()) {
            return nullptr;
        }
        return slots_[static_cast<size_t>(fd)];
    }

    FilePtr Take(s32 fd) {
        std::unique_lock lock{mutex_};
        if (fd < 3 || static_cast<size_t>(fd) >= slots_.size()) {
            return nullptr;
        }
        return std::exchange(slots_[static_cast<size_t>(fd)], nullptr);
    }

private:
    static void PrepareTimeline(OpenFile& file, s32 fd) {
        if (file.timeline) {
            file.timeline->fd = fd;
            file.timeline->id = g_next_timeline_id.fetch_add(1, std::memory_order_relaxed);
            file.timeline->opened_at = Log::Microseconds();
        }
    }

    std::shared_mutex mutex_;
    std::vector<FilePtr> slots_;
};

Table& Files() {
    static Table table;
    return table;
}

bool FirstTime(const std::string& key) {
    static std::mutex mutex;
    static std::unordered_set<std::string> seen;
    std::scoped_lock lock{mutex};
    if (seen.size() >= 1024) {
        return false;
    }
    return seen.insert(key).second;
}

// ---- host I/O ----------------------------------------------------------------------------------

// One event per thread for waiting on its own overlapped requests.
HANDLE IoEvent() {
    struct Holder {
        HANDLE event = nullptr;
        ~Holder() {
            if (event) {
                CloseHandle(event);
            }
        }
    };
    thread_local Holder holder;
    if (!holder.event) {
        holder.event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    }
    return holder.event;
}

// Requests go to Windows in pieces of at most this size (its length argument is 32 bits).
constexpr u64 kMaxChunk = 0x4000'0000;

// Windows notes a page as written (GetWriteWatch) when a read from disk takes hold of it, before the
// bytes are there. A look at the written pages made in that window takes the note and copies the old
// bytes, and nothing notes the page again when the read completes: the card then keeps the old bytes
// (zeros) for good. Found on 26/11/2026 with a 1 MiB pack read in the tunnel; the test program
// src/tests/write_watch_read_test.cpp lost the bytes of 12 of 12 reads without this touch and 0 of 12
// with it. So every page is written to once more after its bytes arrived: the first byte of the
// page is read and then compare-exchanged with itself. That is a real store of the byte's own value
// (the comparison succeeds), and it cannot change the data: if another thread changed the byte in
// between, the comparison fails and the byte is left alone (and that thread's store noted the page).
// A compare-exchange against a fixed zero was used for a day; it fails on every page whose first
// byte is not zero, and whether a failed locked compare-exchange counts as a write for the write
// watch on every processor was never shown (third review, 26/11/2026).
// Known and accepted: if another game thread makes the buffer read-only or gives it back while this
// read is still filling it, the touch faults. That would be a race in the game itself. Asking Windows
// for the pages' state before each touch (VirtualQuery) was measured on 26/11/2026: over the game's
// large arena it costs about 2 ms a frame and brings frames of hundreds of milliseconds (city at
// 720 lines: 10.6 ms and 120 slow frames a minute, against 8.7 ms and none). A list of noted pages
// kept by the port instead was tried too: pages nobody asks about would stay in it for good.
void NoteWritten(u8* bytes, u64 size) {
    constexpr u64 kPage = 0x1000;
    const u64 end = reinterpret_cast<u64>(bytes) + size;
    for (u64 at = reinterpret_cast<u64>(bytes); at < end; at = (at & ~(kPage - 1)) + kPage) {
        const char value = *reinterpret_cast<volatile char*>(at);
        _InterlockedCompareExchange8(reinterpret_cast<char*>(at), value, value);
    }
}

// Reads up to `size` bytes at `offset`. Returns the bytes read (short at the end of the file) or
// a negated errno.
s64 ReadAt(HANDLE handle, void* buf, u64 size, u64 offset) {
    const HANDLE event = IoEvent();
    if (!event) {
        return -kENOMEM;
    }
    u8* dst = static_cast<u8*>(buf);
    u64 done = 0;
    while (done < size) {
        const DWORD chunk = static_cast<DWORD>(std::min<u64>(size - done, kMaxChunk));
        const u64 at = offset + done;
        OVERLAPPED ov{};
        ov.Offset = static_cast<DWORD>(at);
        ov.OffsetHigh = static_cast<DWORD>(at >> 32);
        ov.hEvent = event;
        DWORD got = 0;
        BOOL ok = ReadFile(handle, dst + done, chunk, &got, &ov);
        DWORD error = ok ? ERROR_SUCCESS : GetLastError();
        if (!ok && error == ERROR_IO_PENDING) {
            ok = GetOverlappedResult(handle, &ov, &got, TRUE);
            error = ok ? ERROR_SUCCESS : GetLastError();
        }
        if (!ok) {
            if (error == ERROR_HANDLE_EOF) {
                break;
            }
            if (done > 0) {
                break; // report what was read; the next call meets the error again
            }
            LOG_WARN(kLog, "read of %u bytes at %#llx failed: Windows error %lu", chunk,
                     static_cast<unsigned long long>(at), error);
            return -Vfs::ErrnoFromWin32(error);
        }
        NoteWritten(dst + done, got);
        done += got;
        if (got < chunk) {
            break;
        }
    }
    return static_cast<s64>(done);
}

// Writes `size` bytes at `offset`, or at the end of the file when `append` is set.
s64 WriteAt(HANDLE handle, const void* buf, u64 size, u64 offset, bool append) {
    const HANDLE event = IoEvent();
    if (!event) {
        return -kENOMEM;
    }
    const u8* src = static_cast<const u8*>(buf);
    u64 done = 0;
    while (done < size) {
        const DWORD chunk = static_cast<DWORD>(std::min<u64>(size - done, kMaxChunk));
        const u64 at = offset + done;
        OVERLAPPED ov{};
        ov.Offset = append ? 0xFFFFFFFFu : static_cast<DWORD>(at);
        ov.OffsetHigh = append ? 0xFFFFFFFFu : static_cast<DWORD>(at >> 32);
        ov.hEvent = event;
        DWORD put = 0;
        BOOL ok = WriteFile(handle, src + done, chunk, &put, &ov);
        DWORD error = ok ? ERROR_SUCCESS : GetLastError();
        if (!ok && error == ERROR_IO_PENDING) {
            ok = GetOverlappedResult(handle, &ov, &put, TRUE);
            error = ok ? ERROR_SUCCESS : GetLastError();
        }
        if (!ok) {
            if (done > 0) {
                break;
            }
            LOG_WARN(kLog, "write of %u bytes failed: Windows error %lu", chunk, error);
            return -Vfs::ErrnoFromWin32(error);
        }
        done += put;
        if (put < chunk) {
            break;
        }
    }
    return static_cast<s64>(done);
}

s64 HostFileSize(HANDLE handle) {
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(handle, &size)) {
        return -Vfs::ErrnoFromWin32(GetLastError());
    }
    return size.QuadPart;
}

s32 SetHostFileSize(HANDLE handle, s64 length) {
    FILE_END_OF_FILE_INFO info{};
    info.EndOfFile.QuadPart = length;
    if (!SetFileInformationByHandle(handle, FileEndOfFileInfo, &info, sizeof(info))) {
        return -Vfs::ErrnoFromWin32(GetLastError());
    }
    return 0;
}

void FillRandom(void* buf, u64 size) {
    u8* dst = static_cast<u8*>(buf);
    while (size > 0) {
        const ULONG chunk = static_cast<ULONG>(std::min<u64>(size, 0x1000'0000));
        if (BCryptGenRandom(nullptr, dst, chunk, BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0) {
            LOG_WARN(kLog, "the system random generator failed; the buffer was zeroed");
            std::memset(dst, 0, chunk);
        }
        dst += chunk;
        size -= chunk;
    }
}

// ---- what the game prints -----------------------------------------------------------------------

// Standard output and standard error of the game, collected into lines for the log.
struct Console {
    std::mutex mutex;
    std::string line[2]; // 0 = stdout, 1 = stderr
};

Console& GameConsole() {
    static Console console;
    return console;
}

void EmitLine(int stream, const std::string& line) {
    if (line.empty()) {
        return;
    }
    LOG_INFO("game.stdout", "%s%s", stream == 1 ? "[stderr] " : "", line.c_str());
}

void ConsoleWrite(int stream, const void* buf, u64 size) {
    static std::once_flag at_exit;
    std::call_once(at_exit, [] { std::atexit([] { Vfs::FlushGameOutput(); }); });

    Console& console = GameConsole();
    std::scoped_lock lock{console.mutex};
    std::string& line = console.line[stream];
    const char* src = static_cast<const char*>(buf);
    for (u64 i = 0; i < size; ++i) {
        const char c = src[i];
        if (c == '\n') {
            EmitLine(stream, line);
            line.clear();
        } else if (c == '\t') {
            line.push_back(' ');
        } else if (static_cast<unsigned char>(c) >= 0x20) {
            line.push_back(c);
            if (line.size() >= 800) {
                EmitLine(stream, line);
                line.clear();
            }
        }
    }
}

// ---- stat ----------------------------------------------------------------------------------------

// A stable, non-zero number for a path: stands in for the file serial number.
u32 PathNumber(std::string_view path) {
    u32 h = 2166136261u;
    for (const char c : path) {
        h = (h ^ static_cast<u8>(c)) * 16777619u;
    }
    return h ? h : 1;
}

Timespec FromFileTime(u64 filetime) {
    Timespec ts{};
    if (filetime > kUnixEpochFileTime) {
        const u64 ticks = filetime - kUnixEpochFileTime; // 100 ns units
        ts.tv_sec = static_cast<s64>(ticks / 10'000'000);
        ts.tv_nsec = static_cast<s64>(ticks % 10'000'000) * 100;
    }
    return ts;
}

u32 BlockSizeOf(Vfs::Layout layout) {
    // Preferred I/O size: the package file system works in 64 KiB blocks, the console's own file
    // system in 32 KiB blocks.
    return layout == Vfs::Layout::Pfs ? 0x10000 : 0x8000;
}

struct StatSource {
    bool is_directory = false;
    bool read_only = false;
    Vfs::Layout layout = Vfs::Layout::Ufs;
    u32 mount_id = 0;
    std::string_view guest;
    u64 size = 0;
    u64 create_time = 0;
    u64 access_time = 0;
    u64 write_time = 0;
};

void FillStat(Stat* out, const StatSource& src) {
    std::memset(out, 0, sizeof(*out));
    out->st_dev = src.mount_id;
    out->st_ino = PathNumber(src.guest);
    // Permission bits: everything the location allows. The game folder is read-only.
    const u16 perm = src.read_only ? 0555 : 0777;
    out->st_mode = static_cast<u16>((src.is_directory ? kModeDirectory : kModeRegular) | perm);
    out->st_nlink = src.is_directory ? 2 : 1;
    out->st_atim = FromFileTime(src.access_time);
    out->st_mtim = FromFileTime(src.write_time);
    out->st_ctim = out->st_mtim; // Windows has no separate "status changed" time to offer here
    out->st_birthtim = FromFileTime(src.create_time);
    out->st_size = static_cast<s64>(src.size);
    out->st_blocks = static_cast<s64>((src.size + 511) / 512);
    out->st_blksize = BlockSizeOf(src.layout);
}

void FillDeviceStat(Stat* out, std::string_view guest) {
    std::memset(out, 0, sizeof(*out));
    out->st_ino = PathNumber(guest);
    out->st_mode = static_cast<u16>(kModeCharDevice | 0666);
    out->st_nlink = 1;
    out->st_rdev = out->st_ino;
    out->st_blksize = 0x4000;
}

// ---- directories ---------------------------------------------------------------------------------

std::string_view ParentOf(std::string_view guest) {
    const size_t slash = guest.find_last_of('/');
    return slash == 0 || slash == std::string_view::npos ? std::string_view{"/"}
                                                         : guest.substr(0, slash);
}

void AppendRecord(std::vector<u8>* data, u32 fileno, u8 type, std::string_view name, u16 reclen) {
    const size_t at = data->size();
    data->resize(at + reclen, 0);
    u8* rec = data->data() + at;
    const u8 namlen = static_cast<u8>(name.size());
    std::memcpy(rec + offsetof(Dirent, d_fileno), &fileno, sizeof(fileno));
    std::memcpy(rec + offsetof(Dirent, d_reclen), &reclen, sizeof(reclen));
    rec[offsetof(Dirent, d_type)] = type;
    rec[offsetof(Dirent, d_namlen)] = namlen;
    std::memcpy(rec + offsetof(Dirent, d_name), name.data(), name.size());
}

u16 RecordLength(const std::vector<u8>& data, size_t at) {
    u16 reclen = 0;
    std::memcpy(&reclen, data.data() + at + offsetof(Dirent, d_reclen), sizeof(reclen));
    return reclen;
}

void GrowRecord(std::vector<u8>* data, size_t at, size_t extra) {
    const u16 reclen = static_cast<u16>(RecordLength(*data, at) + extra);
    std::memcpy(data->data() + at + offsetof(Dirent, d_reclen), &reclen, sizeof(reclen));
}

// Builds the bytes the PS4 would hand out for a directory.
//
// Game folder (package file system): records follow each other without gaps; a record is as long
// as the package format's own entry (16 bytes of header + name + zero, rounded up to 8), and the
// directory counts as one or more 64 KiB blocks.
//
// Writable locations (the console's ordinary file system): records are 8 bytes of header + name
// + zero, rounded up to 4, packed into 512-byte blocks; a record never crosses a block and the
// last record of a block is stretched to the block's end.
//
// Both start with "." and "..".
void BuildDirectoryImage(std::string_view guest, Vfs::Layout layout, std::vector<u8>* data,
                         s64* size) {
    std::vector<Vfs::DirEntry> entries;
    if (const s32 err = Vfs::List(guest, &entries); err != 0) {
        LOG_WARN(kLog, "cannot list %.*s (errno %d): shown as empty", static_cast<int>(guest.size()),
                 guest.data(), err);
    }
    struct Item {
        std::string_view name;
        u32 fileno;
        u8 type;
    };
    std::vector<Item> items;
    items.reserve(entries.size() + 2);
    items.push_back({".", PathNumber(guest), kDtDir});
    items.push_back({"..", PathNumber(ParentOf(guest)), kDtDir});
    std::string child;
    for (const Vfs::DirEntry& e : entries) {
        child.assign(guest);
        if (child.back() != '/') {
            child.push_back('/');
        }
        child.append(e.name);
        items.push_back({e.name, PathNumber(child), e.is_directory ? kDtDir : kDtReg});
    }

    data->clear();
    if (layout == Vfs::Layout::Pfs) {
        for (const Item& item : items) {
            const u16 reclen = static_cast<u16>(AlignUp<size_t>(16 + item.name.size() + 1, 8));
            AppendRecord(data, item.fileno, item.type, item.name, reclen);
        }
        *size = static_cast<s64>(std::max<u64>(AlignUp<u64>(data->size(), 0x10000), 0x10000));
        return;
    }

    constexpr size_t kBlock = 512;
    size_t block_start = 0;
    size_t last = 0;
    for (const Item& item : items) {
        const u16 reclen = static_cast<u16>(AlignUp<size_t>(8 + item.name.size() + 1, 4));
        const size_t used = data->size() - block_start;
        if (used + reclen > kBlock) {
            GrowRecord(data, last, kBlock - used);
            data->resize(block_start + kBlock, 0);
            block_start += kBlock;
        }
        last = data->size();
        AppendRecord(data, item.fileno, item.type, item.name, reclen);
    }
    const size_t used = data->size() - block_start;
    if (used < kBlock) {
        GrowRecord(data, last, kBlock - used);
        data->resize(block_start + kBlock, 0);
    }
    *size = static_cast<s64>(data->size());
}

// The caller holds file.mutex. A directory is read from the host when it is opened and again
// whenever reading restarts at offset 0.
void LoadDirectory(OpenFile& file) {
    BuildDirectoryImage(file.guest, file.layout, &file.dir_data, &file.dir_size);
    file.dir_loaded = true;
}

void WarnUnsupportedFlags(const char* path, s32 flags) {
    constexpr s32 kHandled = kOAccMode | kONonBlock | kOAppend | kOSync | kONoFollow | kOCreat |
                             kOTrunc | kOExcl | kODSync | kONoCtty | kODirect | kODirectory |
                             kOCloExec;
    const s32 unknown = flags & ~kHandled;
    if (unknown != 0 && FirstTime("flags:" + std::to_string(unknown))) {
        LOG_WARN(kLog, "open(%s): flag bits %#x are not supported and were ignored", path, unknown);
    }
}

} // namespace

// ---- the C++ interface (kernel/vfs.h) -------------------------------------------------------------

s32 Open(const char* path, s32 flags, u32 mode) {
    if (!path) {
        return -kEFAULT;
    }
    LOG_DEBUG(kLog, "open(%s, flags %#x, mode %#o)", path, flags, mode & 07777);
    const s32 access = flags & kOAccMode;
    if (access == kOAccMode) {
        return -kEINVAL;
    }
    WarnUnsupportedFlags(path, flags);

    Vfs::Node node;
    const bool timeline = Config::Get().fs_timeline;
    bool from_patch = false;
    const s32 found = Vfs::Lookup(path, &node, timeline ? &from_patch : nullptr);
    if (found != 0 && found != kENOENT) {
        return -found;
    }
    // Every pack of the game's art the game asks for is in the log, always (a few hundred lines a
    // session): which art the game loaded, or never asked for, is the first question when
    // something of the world is missing (the finished graffiti of 29/11/2026).
    if (const size_t length = std::strlen(path); length > 5 && _stricmp(path + length - 5, ".xpps") == 0) {
        LOG_INFO(kLog, "pack asked for: %s%s", path, found == kENOENT ? " (NOT FOUND)" : "");
    }

    auto file = std::make_shared<OpenFile>();
    file->guest = node.guest;
    file->host = node.host;
    file->layout = node.layout;
    file->mount_id = node.mount_id;
    file->read_only_mount = node.read_only;

    if (found == 0 && node.kind == Vfs::Kind::Device) {
        file->kind = Vfs::Kind::Device;
        file->device = node.device;
        file->can_read = true;
        file->can_write = true;
        return Files().Add(std::move(file));
    }

    const bool want_write = access != kORdOnly;
    const bool truncate = (flags & kOTrunc) != 0;
    DWORD disposition = OPEN_EXISTING;
    if (found == 0) {
        if ((flags & kOCreat) && (flags & kOExcl)) {
            return -kEEXIST;
        }
        if (node.kind == Vfs::Kind::Directory) {
            if (want_write || truncate) {
                return -kEISDIR;
            }
            file->kind = Vfs::Kind::Directory;
            file->can_read = true;
            LoadDirectory(*file);
            return Files().Add(std::move(file));
        }
        if (flags & kODirectory) {
            return -kENOTDIR;
        }
        if ((want_write || truncate) && node.read_only) {
            LOG_DEBUG(kLog, "open(%s) for writing refused: read-only location", path);
            return -kEROFS;
        }
    } else {
        if (!(flags & kOCreat)) {
            LOG_DEBUG(kLog, "open(%s): no such file", path);
            return -kENOENT;
        }
        if (node.mount_id == 0 || node.host.empty()) {
            return -kENOENT; // nowhere to create it (Vfs logged why)
        }
        if (node.read_only) {
            LOG_DEBUG(kLog, "open(%s) cannot create: read-only location", path);
            return -kEROFS;
        }
        if (flags & kODirectory) {
            // The PS4 would create an empty file and then fail; nothing is created here.
            LOG_WARN(kLog, "open(%s) with O_CREAT and O_DIRECTORY on a missing path: refused",
                     path);
            return -kENOTDIR;
        }
        disposition = (flags & kOExcl) ? CREATE_NEW : OPEN_ALWAYS;
    }

    DWORD desired = FILE_READ_ATTRIBUTES;
    if (access != kOWrOnly) {
        desired |= GENERIC_READ;
    }
    if (want_write || truncate) {
        desired |= GENERIC_WRITE;
    }
    DWORD attributes = FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OVERLAPPED;
    if (flags & (kOSync | kODSync)) {
        attributes |= FILE_FLAG_WRITE_THROUGH;
    }
    // O_DIRECT (the I/O library sets it on the archives) asks for unbuffered I/O. Windows' file
    // cache is used instead: unbuffered handles would force sector-aligned buffers on the game.
    const HANDLE handle =
        CreateFileW(node.host.c_str(), desired, kShareAll, nullptr, disposition, attributes, nullptr);
    if (handle == INVALID_HANDLE_VALUE) {
        const DWORD error = GetLastError();
        const s32 err = Vfs::ErrnoFromWin32(error);
        if (err != kENOENT && err != kEEXIST) {
            LOG_WARN(kLog, "open(%s) failed: Windows error %lu", path, error);
        }
        return -err;
    }
    file->handle = handle; // closed by ~OpenFile on every path below
    if (truncate) {
        if (const s32 err = SetHostFileSize(handle, 0); err != 0) {
            LOG_WARN(kLog, "open(%s): truncation failed (errno %d)", path, -err);
            return err;
        }
    }
    file->kind = Vfs::Kind::File;
    file->can_read = access != kOWrOnly;
    file->can_write = want_write;
    file->append = (flags & kOAppend) != 0;
    if (timeline && file->guest.starts_with("/app0/")) {
        file->timeline.reset(new (std::nothrow) FileTimeline);
    }
    const bool traced = file->timeline != nullptr;
    const s32 fd = traced ? Files().Add(file) : Files().Add(std::move(file));
    if (fd < 0) {
        LOG_WARN(kLog, "open(%s): too many open files", path);
    } else if (traced) {
        const FileTimeline& trace = *file->timeline;
        const s64 size = HostFileSize(handle);
        LOG_INFO(kTimelineLog, "open us=%llu fd=%d id=%llu path=\"%s\" layer=%s size=%llu",
                 trace.opened_at, fd, trace.id, file->guest.c_str(),
                 from_patch ? "patch" : "base",
                 static_cast<unsigned long long>(size >= 0 ? static_cast<u64>(size) : node.size));
    }
    return fd;
}

s32 Close(s32 fd) {
    LOG_DEBUG(kLog, "close(%d)", fd);
    if (fd >= 0 && fd < 3) {
        return 0; // the standard streams stay open for the whole run
    }
    const FilePtr file = Files().Take(fd);
    if (!file) {
        return -kEBADF;
    }
    if (file->timeline) {
        file->timeline->closed = true;
    }
    return 0;
}

s64 Read(s32 fd, void* buf, u64 size) {
    LOG_TRACE(kLog, "read(%d, %llu)", fd, static_cast<unsigned long long>(size));
    const FilePtr file = Files().Get(fd);
    if (!file) {
        return -kEBADF;
    }
    switch (file->kind) {
    case Vfs::Kind::File: {
        if (!file->can_read) {
            return -kEBADF;
        }
        if (size == 0) {
            if (file->timeline) {
                file->timeline->RecordRead(0, 0);
            }
            return 0;
        }
        if (!buf) {
            return -kEFAULT;
        }
        std::scoped_lock lock{file->mutex};
        const u64 offset = static_cast<u64>(file->position);
        const s64 n = ReadAt(file->handle, buf, size, offset);
        if (n > 0) {
            file->position += n;
        }
        if (file->timeline && n >= 0) {
            file->timeline->RecordRead(offset, static_cast<u64>(n), buf);
        }
        return n;
    }
    case Vfs::Kind::Directory:
        if (FirstTime("readdir:" + file->guest)) {
            LOG_WARN(kLog, "read() on directory %s is not supported (use getdirentries)",
                     file->guest.c_str());
        }
        return -kEISDIR;
    case Vfs::Kind::Device:
        if (file->device == Vfs::Device::Random) {
            if (size != 0 && !buf) {
                return -kEFAULT;
            }
            FillRandom(buf, size);
            return static_cast<s64>(size);
        }
        return 0; // null and the standard streams: end of input
    default:
        return -kEBADF;
    }
}

s64 Pread(s32 fd, void* buf, u64 size, s64 offset) {
    LOG_TRACE(kLog, "pread(%d, %llu, %#llx)", fd, static_cast<unsigned long long>(size),
              static_cast<unsigned long long>(offset));
    const FilePtr file = Files().Get(fd);
    if (!file) {
        return -kEBADF;
    }
    switch (file->kind) {
    case Vfs::Kind::File: {
        if (!file->can_read) {
            return -kEBADF;
        }
        if (offset < 0) {
            return -kEINVAL;
        }
        if (size == 0) {
            if (file->timeline) {
                file->timeline->RecordRead(0, 0);
            }
            return 0;
        }
        if (!buf) {
            return -kEFAULT;
        }
        const s64 n = ReadAt(file->handle, buf, size, static_cast<u64>(offset));
        if (file->timeline && n >= 0) {
            file->timeline->RecordRead(static_cast<u64>(offset), static_cast<u64>(n), buf);
        }
        return n;
    }
    case Vfs::Kind::Directory:
        return -kEISDIR;
    case Vfs::Kind::Device:
        if (file->device == Vfs::Device::Random) {
            if (size != 0 && !buf) {
                return -kEFAULT;
            }
            FillRandom(buf, size);
            return static_cast<s64>(size);
        }
        return file->device == Vfs::Device::Null ? 0 : -kESPIPE;
    default:
        return -kEBADF;
    }
}

s64 Write(s32 fd, const void* buf, u64 size) {
    LOG_TRACE(kLog, "write(%d, %llu)", fd, static_cast<unsigned long long>(size));
    const FilePtr file = Files().Get(fd);
    if (!file) {
        return -kEBADF;
    }
    if (size != 0 && !buf) {
        return -kEFAULT;
    }
    switch (file->kind) {
    case Vfs::Kind::File: {
        if (!file->can_write) {
            return -kEBADF;
        }
        if (size == 0) {
            return 0;
        }
        std::scoped_lock lock{file->mutex};
        const s64 n = WriteAt(file->handle, buf, size, static_cast<u64>(file->position), file->append);
        if (n > 0) {
            if (file->append) {
                const s64 end = HostFileSize(file->handle);
                file->position = end >= 0 ? end : file->position + n;
            } else {
                file->position += n;
            }
        }
        return n;
    }
    case Vfs::Kind::Directory:
        return -kEBADF;
    case Vfs::Kind::Device:
        switch (file->device) {
        case Vfs::Device::Stdout:
            ConsoleWrite(0, buf, size);
            return static_cast<s64>(size);
        case Vfs::Device::Stderr:
            ConsoleWrite(1, buf, size);
            return static_cast<s64>(size);
        case Vfs::Device::Null:
        case Vfs::Device::Random:
            return static_cast<s64>(size);
        default:
            return -kEBADF; // standard input
        }
    default:
        return -kEBADF;
    }
}

s64 Pwrite(s32 fd, const void* buf, u64 size, s64 offset) {
    LOG_TRACE(kLog, "pwrite(%d, %llu, %#llx)", fd, static_cast<unsigned long long>(size),
              static_cast<unsigned long long>(offset));
    const FilePtr file = Files().Get(fd);
    if (!file) {
        return -kEBADF;
    }
    if (size != 0 && !buf) {
        return -kEFAULT;
    }
    switch (file->kind) {
    case Vfs::Kind::File:
        if (!file->can_write) {
            return -kEBADF;
        }
        if (offset < 0) {
            return -kEINVAL;
        }
        if (size == 0) {
            return 0;
        }
        // As on FreeBSD, a descriptor opened with O_APPEND still writes at the given offset.
        return WriteAt(file->handle, buf, size, static_cast<u64>(offset), false);
    case Vfs::Kind::Directory:
        return -kEBADF;
    case Vfs::Kind::Device:
        if (file->device == Vfs::Device::Null || file->device == Vfs::Device::Random) {
            return static_cast<s64>(size);
        }
        return -kESPIPE;
    default:
        return -kEBADF;
    }
}

s64 Lseek(s32 fd, s64 offset, s32 whence) {
    LOG_TRACE(kLog, "lseek(%d, %lld, %d)", fd, static_cast<long long>(offset), whence);
    const FilePtr file = Files().Get(fd);
    if (!file) {
        return -kEBADF;
    }
    if (file->kind == Vfs::Kind::Device) {
        if (file->device == Vfs::Device::Null || file->device == Vfs::Device::Random) {
            return 0;
        }
        return -kESPIPE;
    }
    if (whence == kSeekData || whence == kSeekHole) {
        if (FirstTime("seekhole")) {
            LOG_WARN(kLog, "lseek with SEEK_DATA / SEEK_HOLE is not supported");
        }
        return -kENOTTY; // what FreeBSD answers on a file system without hole support
    }
    if (whence != kSeekSet && whence != kSeekCur && whence != kSeekEnd) {
        return -kEINVAL;
    }
    std::scoped_lock lock{file->mutex};
    s64 base = 0;
    if (whence == kSeekCur) {
        base = file->position;
    } else if (whence == kSeekEnd) {
        base = file->kind == Vfs::Kind::Directory ? file->dir_size : HostFileSize(file->handle);
        if (base < 0) {
            return base;
        }
    }
    s64 target = 0;
    if (__builtin_add_overflow(base, offset, &target) || target < 0) {
        return -kEINVAL;
    }
    file->position = target;
    return target;
}

s32 FdStat(s32 fd, Stat* out) {
    LOG_TRACE(kLog, "fstat(%d)", fd);
    if (!out) {
        return -kEFAULT;
    }
    const FilePtr file = Files().Get(fd);
    if (!file) {
        return -kEBADF;
    }
    if (file->kind == Vfs::Kind::Device) {
        FillDeviceStat(out, file->guest);
        return 0;
    }
    StatSource src;
    src.read_only = file->read_only_mount;
    src.layout = file->layout;
    src.mount_id = file->mount_id;
    src.guest = file->guest;
    if (file->kind == Vfs::Kind::Directory) {
        Vfs::Node node;
        if (Vfs::Lookup(file->guest, &node) == 0) { // for the times; the directory may be gone
            src.create_time = node.create_time;
            src.access_time = node.access_time;
            src.write_time = node.write_time;
        }
        src.is_directory = true;
        std::scoped_lock lock{file->mutex};
        src.size = static_cast<u64>(file->dir_size);
        FillStat(out, src);
        return 0;
    }
    BY_HANDLE_FILE_INFORMATION info{};
    if (!GetFileInformationByHandle(file->handle, &info)) {
        const DWORD error = GetLastError();
        LOG_WARN(kLog, "fstat(%d) failed: Windows error %lu", fd, error);
        return -Vfs::ErrnoFromWin32(error);
    }
    const auto value = [](const FILETIME& ft) {
        return (static_cast<u64>(ft.dwHighDateTime) << 32) | ft.dwLowDateTime;
    };
    src.size = (static_cast<u64>(info.nFileSizeHigh) << 32) | info.nFileSizeLow;
    src.create_time = value(info.ftCreationTime);
    src.access_time = value(info.ftLastAccessTime);
    src.write_time = value(info.ftLastWriteTime);
    FillStat(out, src);
    return 0;
}

s32 PathStat(const char* path, Stat* out) {
    if (!path || !out) {
        return -kEFAULT;
    }
    LOG_DEBUG(kLog, "stat(%s)", path);
    Vfs::Node node;
    if (const s32 err = Vfs::Lookup(path, &node); err != 0) {
        return -err;
    }
    if (node.kind == Vfs::Kind::Device) {
        FillDeviceStat(out, node.guest);
        return 0;
    }
    StatSource src;
    src.is_directory = node.kind == Vfs::Kind::Directory;
    src.read_only = node.read_only;
    src.layout = node.layout;
    src.mount_id = node.mount_id;
    src.guest = node.guest;
    src.size = node.size;
    src.create_time = node.create_time;
    src.access_time = node.access_time;
    src.write_time = node.write_time;
    if (src.is_directory) {
        std::vector<u8> image;
        s64 size = 0;
        BuildDirectoryImage(node.guest, node.layout, &image, &size);
        src.size = static_cast<u64>(size);
    }
    FillStat(out, src);
    return 0;
}

s32 Fsync(s32 fd) {
    LOG_TRACE(kLog, "fsync(%d)", fd);
    const FilePtr file = Files().Get(fd);
    if (!file) {
        return -kEBADF;
    }
    if (file->kind == Vfs::Kind::File && file->can_write && !FlushFileBuffers(file->handle)) {
        const DWORD error = GetLastError();
        LOG_WARN(kLog, "fsync(%d) failed: Windows error %lu", fd, error);
        return -Vfs::ErrnoFromWin32(error);
    }
    return 0;
}

s32 Ftruncate(s32 fd, s64 length) {
    LOG_DEBUG(kLog, "ftruncate(%d, %lld)", fd, static_cast<long long>(length));
    const FilePtr file = Files().Get(fd);
    if (!file) {
        return -kEBADF;
    }
    if (file->kind != Vfs::Kind::File || !file->can_write || length < 0) {
        return -kEINVAL;
    }
    return SetHostFileSize(file->handle, length);
}

s32 Truncate(const char* path, s64 length) {
    if (!path) {
        return -kEFAULT;
    }
    LOG_DEBUG(kLog, "truncate(%s, %lld)", path, static_cast<long long>(length));
    Vfs::Node node;
    if (const s32 err = Vfs::Lookup(path, &node); err != 0) {
        return -err;
    }
    if (node.kind == Vfs::Kind::Directory) {
        return -kEISDIR;
    }
    if (node.kind != Vfs::Kind::File || length < 0) {
        return -kEINVAL;
    }
    if (node.read_only) {
        return -kEROFS;
    }
    const HANDLE handle = CreateFileW(node.host.c_str(), GENERIC_WRITE, kShareAll, nullptr,
                                      OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (handle == INVALID_HANDLE_VALUE) {
        const DWORD error = GetLastError();
        LOG_WARN(kLog, "truncate(%s) failed: Windows error %lu", path, error);
        return -Vfs::ErrnoFromWin32(error);
    }
    const s32 result = SetHostFileSize(handle, length);
    CloseHandle(handle);
    return result;
}

s64 Getdirentries(s32 fd, void* buf, u64 size, s64* base) {
    LOG_DEBUG(kLog, "getdirentries(%d, %llu)", fd, static_cast<unsigned long long>(size));
    const FilePtr file = Files().Get(fd);
    if (!file) {
        return -kEBADF;
    }
    if (file->kind != Vfs::Kind::Directory) {
        return -kEINVAL;
    }
    if (!buf) {
        return -kEFAULT;
    }
    std::scoped_lock lock{file->mutex};
    if (file->position == 0 || !file->dir_loaded) {
        LoadDirectory(*file);
    }
    if (base) {
        *base = file->position;
    }
    if (file->position >= file->dir_size) {
        return 0;
    }
    const std::vector<u8>& data = file->dir_data;
    u8* dst = static_cast<u8*>(buf);

    if (file->layout == Vfs::Layout::Pfs) {
        // Whole records, as many as fit. After the last one the position jumps to the end of the
        // directory's block, so the next call reports the end.
        size_t at = 0;
        while (at < data.size() && static_cast<s64>(at) < file->position) {
            at += RecordLength(data, at);
        }
        u64 written = 0;
        while (at < data.size()) {
            const u16 reclen = RecordLength(data, at);
            if (written + reclen > size) {
                break;
            }
            std::memcpy(dst + written, data.data() + at, reclen);
            written += reclen;
            at += reclen;
        }
        if (written == 0 && at < data.size()) {
            return -kEINVAL; // the buffer cannot hold even one record
        }
        file->position = at >= data.size() ? file->dir_size : static_cast<s64>(at);
        return static_cast<s64>(written);
    }

    // Ordinary file system: whole 512-byte blocks.
    const u64 room = AlignDown<u64>(size, 512);
    if (room == 0 || file->position % 512 != 0) {
        return -kEINVAL;
    }
    const u64 n = std::min<u64>(room, static_cast<u64>(file->dir_size - file->position));
    std::memcpy(dst, data.data() + file->position, n);
    file->position += static_cast<s64>(n);
    return static_cast<s64>(n);
}

s32 Mkdir(const char* path, u32 mode) {
    if (!path) {
        return -kEFAULT;
    }
    LOG_DEBUG(kLog, "mkdir(%s, %#o)", path, mode & 07777);
    Vfs::Node node;
    const s32 found = Vfs::Lookup(path, &node);
    if (found == 0) {
        return -kEEXIST;
    }
    if (found != kENOENT) {
        return -found;
    }
    if (node.mount_id == 0 || node.host.empty()) {
        return -kENOENT;
    }
    if (node.read_only) {
        return -kEROFS;
    }
    if (!CreateDirectoryW(node.host.c_str(), nullptr)) {
        const DWORD error = GetLastError();
        const s32 err = Vfs::ErrnoFromWin32(error);
        if (err != kENOENT && err != kEEXIST) {
            LOG_WARN(kLog, "mkdir(%s) failed: Windows error %lu", path, error);
        }
        return -err;
    }
    return 0;
}

s32 Rmdir(const char* path) {
    if (!path) {
        return -kEFAULT;
    }
    LOG_DEBUG(kLog, "rmdir(%s)", path);
    Vfs::Node node;
    if (const s32 err = Vfs::Lookup(path, &node); err != 0) {
        return -err;
    }
    if (node.kind != Vfs::Kind::Directory) {
        return -kENOTDIR;
    }
    if (node.read_only) {
        return -kEROFS;
    }
    if (node.mount_root) {
        return -kEBUSY;
    }
    if (!RemoveDirectoryW(node.host.c_str())) {
        const DWORD error = GetLastError();
        const s32 err = Vfs::ErrnoFromWin32(error);
        if (err != kENOTEMPTY) {
            LOG_WARN(kLog, "rmdir(%s) failed: Windows error %lu", path, error);
        }
        return -err;
    }
    return 0;
}

s32 Unlink(const char* path) {
    if (!path) {
        return -kEFAULT;
    }
    LOG_DEBUG(kLog, "unlink(%s)", path);
    Vfs::Node node;
    if (const s32 err = Vfs::Lookup(path, &node); err != 0) {
        return -err;
    }
    if (node.kind != Vfs::Kind::File) {
        return -kEPERM; // directories go through rmdir; devices cannot be removed
    }
    if (node.read_only) {
        return -kEROFS;
    }
    if (!DeleteFileW(node.host.c_str())) {
        DWORD error = GetLastError();
        if (error == ERROR_ACCESS_DENIED) {
            // A file carrying Windows' read-only attribute: the PS4 has no such obstacle.
            const DWORD attrs = GetFileAttributesW(node.host.c_str());
            if (attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_READONLY) &&
                SetFileAttributesW(node.host.c_str(), attrs & ~FILE_ATTRIBUTE_READONLY) &&
                DeleteFileW(node.host.c_str())) {
                return 0;
            }
            error = ERROR_ACCESS_DENIED;
        }
        LOG_WARN(kLog, "unlink(%s) failed: Windows error %lu", path, error);
        return -Vfs::ErrnoFromWin32(error);
    }
    return 0;
}

s32 Rename(const char* from, const char* to) {
    if (!from || !to) {
        return -kEFAULT;
    }
    LOG_DEBUG(kLog, "rename(%s, %s)", from, to);
    Vfs::Node src;
    if (const s32 err = Vfs::Lookup(from, &src); err != 0) {
        return -err;
    }
    Vfs::Node dst;
    const s32 dst_found = Vfs::Lookup(to, &dst);
    if (dst_found != 0 && dst_found != kENOENT) {
        return -dst_found;
    }
    if (src.kind == Vfs::Kind::Device || dst.kind == Vfs::Kind::Device) {
        return -kEINVAL;
    }
    if (dst.mount_id == 0 || dst.host.empty()) {
        return -kENOENT;
    }
    if (src.read_only || dst.read_only) {
        return -kEROFS;
    }
    if (src.mount_id != dst.mount_id) {
        return -kEXDEV;
    }
    if (src.mount_root || dst.mount_root) {
        return -kEBUSY;
    }
    if (src.guest == dst.guest) {
        return 0;
    }
    const bool src_is_dir = src.kind == Vfs::Kind::Directory;
    if (src_is_dir && dst.guest.size() > src.guest.size() &&
        dst.guest.compare(0, src.guest.size(), src.guest) == 0 &&
        dst.guest[src.guest.size()] == '/') {
        return -kEINVAL; // a directory cannot move into itself
    }
    if (dst_found == 0) {
        const bool dst_is_dir = dst.kind == Vfs::Kind::Directory;
        if (src_is_dir && !dst_is_dir) {
            return -kENOTDIR;
        }
        if (!src_is_dir && dst_is_dir) {
            return -kEISDIR;
        }
        // An existing empty directory is replaced; Windows wants it gone first.
        if (dst_is_dir && !RemoveDirectoryW(dst.host.c_str())) {
            return -Vfs::ErrnoFromWin32(GetLastError());
        }
    }
    if (!MoveFileExW(src.host.c_str(), dst.host.c_str(), MOVEFILE_REPLACE_EXISTING)) {
        const DWORD error = GetLastError();
        LOG_WARN(kLog, "rename(%s, %s) failed: Windows error %lu", from, to, error);
        return -Vfs::ErrnoFromWin32(error);
    }
    return 0;
}

} // namespace Kernel::Fs

void Vfs::FlushGameOutput() {
    using namespace Kernel::Fs;
    Console& console = GameConsole();
    std::scoped_lock lock{console.mutex};
    for (int stream = 0; stream < 2; ++stream) {
        EmitLine(stream, console.line[stream]);
        console.line[stream].clear();
    }
}

// ---- the functions the game imports --------------------------------------------------------------
//
// Two conventions exist on the PS4 for the same operations. The "sceKernel" functions return the
// result or, on failure, the errno value combined with 0x80020000 (a negative number). The POSIX
// names return -1 and leave the errno value in the thread's errno cell. The sceKernel functions
// are thin layers over the POSIX ones on the console, so they set the errno cell as well.
namespace {

using namespace Kernel;
using namespace Kernel::Fs;

void SetErrno(s32 value) {
    if (s32* cell = GuestThread::Errno()) {
        *cell = value;
    }
}

// Converts "result or negated errno" into the sceKernel convention.
template <typename T>
T SceResult(T result) {
    if (result < 0) {
        const s32 err = static_cast<s32>(-result);
        SetErrno(err);
        return static_cast<T>(SceError(err)); // sign-extends for 64-bit results, as the callers expect
    }
    return result;
}

// Converts "result or negated errno" into the POSIX convention.
template <typename T>
T PosixResult(T result) {
    if (result < 0) {
        SetErrno(static_cast<s32>(-result));
        return static_cast<T>(-1);
    }
    return result;
}

// int sceKernelOpen(const char* path, int flags, SceKernelMode mode): opens or creates a file,
// or opens a directory for sceKernelGetdirentries. `mode` (permission bits for a new file) has
// no counterpart on Windows and is ignored.
PS4_ABI s32 sceKernelOpen(const char* path, s32 flags, u32 mode) {
    return SceResult(Open(path, flags, mode));
}

PS4_ABI s32 sceKernelClose(s32 fd) {
    return SceResult(Close(fd));
}

// ssize_t sceKernelRead(int fd, void* buf, size_t nbytes): reads at the descriptor's position.
PS4_ABI s64 sceKernelRead(s32 fd, void* buf, u64 nbytes) {
    return SceResult(Read(fd, buf, nbytes));
}

PS4_ABI s64 sceKernelWrite(s32 fd, const void* buf, u64 nbytes) {
    return SceResult(Write(fd, buf, nbytes));
}

// ssize_t sceKernelPread(int fd, void* buf, size_t nbytes, off_t offset): reads at `offset`
// without touching the descriptor's position. The hot path of the game's I/O library.
PS4_ABI s64 sceKernelPread(s32 fd, void* buf, u64 nbytes, s64 offset) {
    return SceResult(Pread(fd, buf, nbytes, offset));
}

PS4_ABI s64 sceKernelPwrite(s32 fd, const void* buf, u64 nbytes, s64 offset) {
    return SceResult(Pwrite(fd, buf, nbytes, offset));
}

// off_t sceKernelLseek(int fd, off_t offset, int whence). SEEK_DATA and SEEK_HOLE are refused.
PS4_ABI s64 sceKernelLseek(s32 fd, s64 offset, s32 whence) {
    return SceResult(Lseek(fd, offset, whence));
}

// int sceKernelFstat(int fd, SceKernelStat* sb). Owner ids and flags are zero; the "status
// changed" time repeats the modification time.
PS4_ABI s32 sceKernelFstat(s32 fd, Stat* sb) {
    return SceResult(FdStat(fd, sb));
}

PS4_ABI s32 sceKernelStat(const char* path, Stat* sb) {
    return SceResult(PathStat(path, sb));
}

PS4_ABI s32 sceKernelFsync(s32 fd) {
    return SceResult(Fsync(fd));
}

PS4_ABI s32 sceKernelFtruncate(s32 fd, s64 length) {
    return SceResult(Ftruncate(fd, length));
}

PS4_ABI s32 sceKernelTruncate(const char* path, s64 length) {
    return SceResult(Truncate(path, length));
}

// int sceKernelGetdirentries(int fd, char* buf, int nbytes, long* basep): fills `buf` with
// directory records (struct dirent) and returns the bytes written, 0 at the end. `basep`, when
// given, receives the position the records were read from.
PS4_ABI s32 sceKernelGetdirentries(s32 fd, char* buf, s32 nbytes, s64* basep) {
    if (nbytes < 0) {
        return SceResult<s32>(-kEINVAL);
    }
    return SceResult(static_cast<s32>(Getdirentries(fd, buf, static_cast<u64>(nbytes), basep)));
}

// int sceKernelMkdir(const char* path, SceKernelMode mode). `mode` is ignored.
PS4_ABI s32 sceKernelMkdir(const char* path, u32 mode) {
    return SceResult(Mkdir(path, mode));
}

// int sceKernelRmdir(const char* path): removes an empty directory.
PS4_ABI s32 sceKernelRmdir(const char* path) {
    return SceResult(Rmdir(path));
}

PS4_ABI s32 sceKernelUnlink(const char* path) {
    return SceResult(Unlink(path));
}

// int sceKernelRename(const char* from, const char* to): within one location only.
PS4_ABI s32 sceKernelRename(const char* from, const char* to) {
    return SceResult(Rename(from, to));
}

// ssize_t _read(int fd, void* buf, size_t nbytes) and _write: the system call wrappers the game's
// C library uses for the standard streams (it sends every other descriptor to its I/O library).
PS4_ABI s64 PosixRead(s32 fd, void* buf, u64 nbytes) {
    return PosixResult(Read(fd, buf, nbytes));
}

PS4_ABI s64 PosixWrite(s32 fd, const void* buf, u64 nbytes) {
    return PosixResult(Write(fd, buf, nbytes));
}

HLE_FUNCTION("libkernel", "sceKernelOpen", sceKernelOpen);
HLE_FUNCTION("libkernel", "sceKernelClose", sceKernelClose);
HLE_FUNCTION("libkernel", "sceKernelRead", sceKernelRead);
HLE_FUNCTION("libkernel", "sceKernelWrite", sceKernelWrite);
HLE_FUNCTION("libkernel", "sceKernelPread", sceKernelPread);
HLE_FUNCTION("libkernel", "sceKernelPwrite", sceKernelPwrite);
HLE_FUNCTION("libkernel", "sceKernelLseek", sceKernelLseek);
HLE_FUNCTION("libkernel", "sceKernelFstat", sceKernelFstat);
HLE_FUNCTION("libkernel", "sceKernelStat", sceKernelStat);
HLE_FUNCTION("libkernel", "sceKernelFsync", sceKernelFsync);
HLE_FUNCTION("libkernel", "sceKernelFtruncate", sceKernelFtruncate);
HLE_FUNCTION("libkernel", "sceKernelTruncate", sceKernelTruncate);
HLE_FUNCTION("libkernel", "sceKernelGetdirentries", sceKernelGetdirentries);
HLE_FUNCTION("libkernel", "sceKernelMkdir", sceKernelMkdir);
HLE_FUNCTION("libkernel", "sceKernelRmdir", sceKernelRmdir);
HLE_FUNCTION("libkernel", "sceKernelUnlink", sceKernelUnlink);
HLE_FUNCTION("libkernel", "sceKernelRename", sceKernelRename);
HLE_FUNCTION("libkernel", "_read", PosixRead);
HLE_FUNCTION("libkernel", "_write", PosixWrite);

} // namespace
