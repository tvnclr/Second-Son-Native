// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

#include "base/types.h"

// The game's view of the file system, in two layers.
//
// Vfs (src/kernel/vfs.cpp) turns a PS4 path into a place on this machine:
//
//   /app0, /hostapp   the game folder, read-only: the update (Config game_patch_dir) laid over the
//                     base game (game_base_dir); a file of the update hides the base game's file.
//                     With game_voice_language, the game's voice files under /app0/art/cache are
//                     read in that language (vfs.cpp, "The voice language")
//   /data             <user_dir>\data        writable; development paths the game still knows
//   /download0        <user_dir>\download0   writable; downloaded content area
//   /temp0, /temp     <user_dir>\temp0       writable; scratch area
//   /dev/...          a few devices (null, random, standard streams), no host file behind them
//   anything else     does not exist (logged once per path); other libraries add their own
//                     locations with Vfs::Mount, for example a save data folder at /savedata0
//
// PS4 paths are case-sensitive and use '/'. A path is normalised before it is mapped ("//", "."
// and ".." are resolved inside the PS4 name space), and every name is checked before it is handed
// to Windows, so no path can leave the folder it is mapped to.
//
// Kernel::Fs (src/kernel/fs.cpp) holds the file descriptors and implements the PS4's file
// functions (sceKernelOpen, sceKernelPread, ...) on top of Vfs. Its C++ interface below is what
// those functions are made of; other parts of the program may use it to read game files.
namespace Vfs {

enum class Kind : u8 { Missing, File, Directory, Device };
enum class Device : u8 { None, Null, Stdin, Stdout, Stderr, Random };

// How the PS4 presents directory contents on a location. The package file system of the game
// folder ("PFS") and the console's ordinary file system ("UFS") lay out directory entries
// differently; sceKernelGetdirentries reproduces the difference.
enum class Layout : u8 { Pfs, Ufs };

// What Lookup found.
struct Node {
    Kind kind = Kind::Missing;
    Device device = Device::None;
    Layout layout = Layout::Ufs;
    bool read_only = false;   // the location refuses every create, write, rename and delete
    bool case_folded = false; // found only by ignoring letter case
    bool mount_root = false;  // the path is the top folder of a location ("/app0")
    u32 mount_id = 0;         // 0 = no location owns the path
    std::string guest;        // the normalised PS4 path
    // Absolute Windows path in "\\?\" form. For a missing path inside a known location: where it
    // would be created (first layer). Empty for devices and for paths no location owns.
    std::wstring host;
    u64 size = 0;             // files only
    u64 create_time = 0;      // Windows FILETIME values (100 ns units since 1601, UTC)
    u64 access_time = 0;
    u64 write_time = 0;
};

// Builds the default table from Config::Get() and creates the writable folders. Runs by itself
// on the first use of any function below; calling it again does nothing.
void Init();

// Adds a location. `host_dirs` are searched in order (the first one that has a file wins); a
// writable location must have exactly one. Replaces a location with the same PS4 path. Returns
// false when `guest_dir` is not an absolute PS4 path or no host folder is given.
bool Mount(std::string_view guest_dir, const std::vector<std::wstring>& host_dirs, bool read_only,
           Layout layout);
inline bool Mount(std::string_view guest_dir, const std::wstring& host_dir, bool read_only) {
    return Mount(guest_dir, std::vector<std::wstring>{host_dir}, read_only, Layout::Ufs);
}
bool Unmount(std::string_view guest_dir);

// "<Config user_dir>\<sub_folder>", created if needed, for libraries that keep data of the game
// (save data, trophies). Empty when no user folder is configured or it cannot be created.
std::wstring UserDir(std::wstring_view sub_folder);

// Resolves "//", "." and ".." and checks the lengths the PS4 allows (1023 bytes in all, 255 per
// name). A path that does not start with '/' is taken as relative to /app0. Returns 0 or an
// errno value (Kernel::kENOENT for an empty path, Kernel::kENAMETOOLONG).
s32 Normalize(std::string_view path, std::string* out);

// Finds what a PS4 path refers to. Returns 0 when it exists (file, directory or device);
// Kernel::kENOENT when it does not, with `out` still describing the location (read_only, host)
// so the caller can create it; another errno value when the path itself is unusable.
// The exact name is tried in every layer first; a name that matches only when letter case is
// ignored is accepted after that, and logged.
// from_patch, when supplied for a successful host lookup, identifies the selected game layer.
s32 Lookup(std::string_view path, Node* out, bool* from_patch = nullptr);

struct DirEntry {
    std::string name; // UTF-8, as the game will see it
    bool is_directory = false;
};
// Contents of a directory, merged over the layers of its location, sorted by name, without "."
// and "..". Returns 0 or an errno value (kENOENT, kENOTDIR).
s32 List(std::string_view path, std::vector<DirEntry>* out);

// Convenience for host code: the whole content of a game file. False when it cannot be read.
bool ReadWhole(std::string_view path, std::vector<u8>* out);

// The errno value for a Windows error code (GetLastError).
s32 ErrnoFromWin32(u32 code);

// Writes out what the game printed to standard output or error without a final newline. Meant to
// run when the program shuts down.
void FlushGameOutput();

} // namespace Vfs

namespace Kernel::Fs {

// Flags of open, as FreeBSD 9 and the PS4 define them.
inline constexpr s32 kORdOnly = 0x0000;
inline constexpr s32 kOWrOnly = 0x0001;
inline constexpr s32 kORdWr = 0x0002;
inline constexpr s32 kOAccMode = 0x0003;
inline constexpr s32 kONonBlock = 0x0004;
inline constexpr s32 kOAppend = 0x0008;
inline constexpr s32 kOShLock = 0x0010;
inline constexpr s32 kOExLock = 0x0020;
inline constexpr s32 kOAsync = 0x0040;
inline constexpr s32 kOSync = 0x0080; // also O_FSYNC
inline constexpr s32 kONoFollow = 0x0100;
inline constexpr s32 kOCreat = 0x0200;
inline constexpr s32 kOTrunc = 0x0400;
inline constexpr s32 kOExcl = 0x0800;
inline constexpr s32 kODSync = 0x1000;
inline constexpr s32 kONoCtty = 0x8000;
inline constexpr s32 kODirect = 0x0001'0000;
inline constexpr s32 kODirectory = 0x0002'0000;
inline constexpr s32 kOExec = 0x0004'0000;
inline constexpr s32 kOCloExec = 0x0010'0000;

inline constexpr s32 kSeekSet = 0;
inline constexpr s32 kSeekCur = 1;
inline constexpr s32 kSeekEnd = 2;
inline constexpr s32 kSeekData = 3;
inline constexpr s32 kSeekHole = 4;

// File type bits of Stat::st_mode.
inline constexpr u16 kModeTypeMask = 0170000;
inline constexpr u16 kModeCharDevice = 0020000;
inline constexpr u16 kModeDirectory = 0040000;
inline constexpr u16 kModeRegular = 0100000;

// Dirent::d_type values.
inline constexpr u8 kDtChr = 2;
inline constexpr u8 kDtDir = 4;
inline constexpr u8 kDtReg = 8;

struct Timespec {
    s64 tv_sec;
    s64 tv_nsec;
};
static_assert(sizeof(Timespec) == 16);

// struct stat of FreeBSD 9 on amd64, which the PS4 kept.
struct Stat {
    u32 st_dev;
    u32 st_ino;
    u16 st_mode;
    u16 st_nlink;
    u32 st_uid;
    u32 st_gid;
    u32 st_rdev;
    Timespec st_atim;
    Timespec st_mtim;
    Timespec st_ctim;
    s64 st_size;
    s64 st_blocks; // 512-byte units
    u32 st_blksize;
    u32 st_flags;
    u32 st_gen;
    s32 st_lspare;
    Timespec st_birthtim;
};
static_assert(sizeof(Stat) == 120);
static_assert(offsetof(Stat, st_mode) == 8);
static_assert(offsetof(Stat, st_atim) == 24);
static_assert(offsetof(Stat, st_mtim) == 40);
static_assert(offsetof(Stat, st_ctim) == 56);
static_assert(offsetof(Stat, st_size) == 72);
static_assert(offsetof(Stat, st_blocks) == 80);
static_assert(offsetof(Stat, st_blksize) == 88);
static_assert(offsetof(Stat, st_birthtim) == 104);

// struct dirent of FreeBSD 9: what sceKernelGetdirentries writes. A record occupies d_reclen
// bytes; the name is followed by a zero byte and padding.
struct Dirent {
    u32 d_fileno; // 0 = unused record
    u16 d_reclen;
    u8 d_type;
    u8 d_namlen;
    char d_name[256];
};
static_assert(sizeof(Dirent) == 264);
static_assert(offsetof(Dirent, d_reclen) == 4);
static_assert(offsetof(Dirent, d_type) == 6);
static_assert(offsetof(Dirent, d_namlen) == 7);
static_assert(offsetof(Dirent, d_name) == 8);

// The functions below behave like the POSIX calls of the same name on the PS4, except for how
// they report failure: the result is the negated errno value (-Kernel::kENOENT, ...) and the
// thread's errno cell is left alone. Descriptors 0, 1 and 2 are the standard streams and stay
// open; new descriptors take the lowest free number from 3 up. Every function is safe to call
// from several threads, also on the same descriptor; Pread and Pwrite on one descriptor run in
// parallel.
s32 Open(const char* path, s32 flags, u32 mode);
s32 Close(s32 fd);
s64 Read(s32 fd, void* buf, u64 size);
s64 Write(s32 fd, const void* buf, u64 size);
s64 Pread(s32 fd, void* buf, u64 size, s64 offset);
s64 Pwrite(s32 fd, const void* buf, u64 size, s64 offset);
s64 Lseek(s32 fd, s64 offset, s32 whence);
s32 FdStat(s32 fd, Stat* out);
s32 PathStat(const char* path, Stat* out);
s32 Fsync(s32 fd);
s32 Ftruncate(s32 fd, s64 length);
s32 Truncate(const char* path, s64 length);
s64 Getdirentries(s32 fd, void* buf, u64 size, s64* base);
s32 Mkdir(const char* path, u32 mode);
s32 Rmdir(const char* path);
s32 Unlink(const char* path);
s32 Rename(const char* from, const char* to);

// Number of descriptors open right now, the three standard streams included.
u32 OpenCount();

} // namespace Kernel::Fs
