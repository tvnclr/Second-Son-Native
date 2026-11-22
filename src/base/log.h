// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "base/types.h"

// One log for the whole program: console and, when Init gets a path, a file. Thread-safe. Each line
// carries the milliseconds since start, the thread id, the level and a channel ("loader",
// "kernel.mem", "hle", ...), so a run can be filtered by subsystem.
namespace Log {

enum class Level : u8 { Trace, Debug, Info, Warn, Error };

void Init(const wchar_t* file_path, Level min_level); // file_path may be null (console only)
void SetLevel(Level min_level);
bool Enabled(Level level);
void Write(Level level, const char* channel, const char* fmt, ...) __attribute__((format(printf, 3, 4)));
void Flush();
u64 Milliseconds(); // since the program started: the clock the lines carry
u64 Microseconds(); // same monotonic clock for correlating events across threads

} // namespace Log

#define LOG_TRACE(channel, ...)                                                                    \
    do {                                                                                           \
        if (::Log::Enabled(::Log::Level::Trace))                                                   \
            ::Log::Write(::Log::Level::Trace, channel, __VA_ARGS__);                               \
    } while (0)
#define LOG_DEBUG(channel, ...)                                                                    \
    do {                                                                                           \
        if (::Log::Enabled(::Log::Level::Debug))                                                   \
            ::Log::Write(::Log::Level::Debug, channel, __VA_ARGS__);                               \
    } while (0)
#define LOG_INFO(channel, ...) ::Log::Write(::Log::Level::Info, channel, __VA_ARGS__)
#define LOG_WARN(channel, ...) ::Log::Write(::Log::Level::Warn, channel, __VA_ARGS__)
#define LOG_ERROR(channel, ...) ::Log::Write(::Log::Level::Error, channel, __VA_ARGS__)
