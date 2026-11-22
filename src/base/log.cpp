// SPDX-License-Identifier: GPL-3.0-or-later
#include "base/log.h"

#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include <windows.h>

// Every line is handed to the operating system as soon as it is formatted (one WriteFile per
// sink, no buffer of ours). That costs a system call per line, but a run that dies half-way,
// which is the normal case while the port is young, still leaves a complete log on disk.
namespace Log {
namespace {

struct State {
    CRITICAL_SECTION lock; // re-entrant on purpose: the crash reporter may log on a thread that
                           // faulted while it was already inside Write
    HANDLE console = INVALID_HANDLE_VALUE;
    HANDLE file = INVALID_HANDLE_VALUE;
    LARGE_INTEGER start{};
    LARGE_INTEGER frequency{};

    State() {
        InitializeCriticalSection(&lock);
        QueryPerformanceFrequency(&frequency);
        QueryPerformanceCounter(&start);
        console = GetStdHandle(STD_OUTPUT_HANDLE);
    }
};

// Built on first use and never destroyed: code that runs before main() (static initialisers) and
// code that runs while the process is being torn down can both log.
State& GetState() {
    static State* state = new State;
    return *state;
}

std::atomic<u8> g_min_level{static_cast<u8>(Level::Info)};

char LevelLetter(Level level) {
    switch (level) {
    case Level::Trace:
        return 'T';
    case Level::Debug:
        return 'D';
    case Level::Info:
        return 'I';
    case Level::Warn:
        return 'W';
    case Level::Error:
        return 'E';
    }
    return '?';
}

void WriteAll(HANDLE handle, const char* data, size_t size) {
    if (handle == INVALID_HANDLE_VALUE || handle == nullptr) {
        return;
    }
    while (size > 0) {
        DWORD written = 0;
        if (!WriteFile(handle, data, static_cast<DWORD>(size), &written, nullptr) || written == 0) {
            return; // a closed pipe or a full disk must not take the program down
        }
        data += written;
        size -= written;
    }
}

} // namespace

void Init(const wchar_t* file_path, Level min_level) {
    State& state = GetState();
    SetLevel(min_level);
    EnterCriticalSection(&state.lock);
    if (state.file != INVALID_HANDLE_VALUE) {
        CloseHandle(state.file);
        state.file = INVALID_HANDLE_VALUE;
    }
    bool failed = false;
    if (file_path != nullptr && file_path[0] != L'\0') {
        // A new file per run; others may read it while we write (tail, editors).
        state.file = CreateFileW(file_path, GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_DELETE,
                                 nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        failed = state.file == INVALID_HANDLE_VALUE;
    }
    LeaveCriticalSection(&state.lock);
    if (failed) {
        Write(Level::Warn, "log", "cannot create the log file (error %lu): console only",
              GetLastError());
    }
}

void SetLevel(Level min_level) {
    g_min_level.store(static_cast<u8>(min_level), std::memory_order_relaxed);
}

bool Enabled(Level level) {
    return static_cast<u8>(level) >= g_min_level.load(std::memory_order_relaxed);
}

u64 Milliseconds() {
    State& state = GetState();
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    return static_cast<u64>(now.QuadPart - state.start.QuadPart) * 1000ull /
           static_cast<u64>(state.frequency.QuadPart);
}

u64 Microseconds() {
    State& state = GetState();
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    const u64 ticks = static_cast<u64>(now.QuadPart - state.start.QuadPart);
    const u64 frequency = static_cast<u64>(state.frequency.QuadPart);
    return ticks / frequency * 1000000ull + ticks % frequency * 1000000ull / frequency;
}

void Write(Level level, const char* channel, const char* fmt, ...) {
    if (!Enabled(level)) {
        return;
    }
    State& state = GetState();
    const u64 ms = Milliseconds();

    // Short lines (nearly all of them) are formatted on the stack; a long one gets a heap buffer.
    char stack_buffer[1024];
    char* line = stack_buffer;
    size_t capacity = sizeof(stack_buffer);
    int head = std::snprintf(line, capacity, "[%5llu.%03llu] [%5lu] %c %-13s ", ms / 1000,
                             ms % 1000, GetCurrentThreadId(), LevelLetter(level),
                             channel != nullptr ? channel : "");
    if (head < 0) {
        head = 0;
    }
    if (static_cast<size_t>(head) > capacity - 2) {
        head = static_cast<int>(capacity - 2);
    }

    va_list args;
    va_start(args, fmt);
    va_list args_again;
    va_copy(args_again, args);
    int body = std::vsnprintf(line + head, capacity - head - 1, fmt, args);
    va_end(args);
    if (body < 0) {
        body = 0;
    }
    if (static_cast<size_t>(head + body) > capacity - 2) {
        const size_t needed = static_cast<size_t>(head) + static_cast<size_t>(body) + 2;
        char* heap = static_cast<char*>(std::malloc(needed));
        if (heap != nullptr) {
            std::memcpy(heap, stack_buffer, static_cast<size_t>(head));
            std::vsnprintf(heap + head, needed - head - 1, fmt, args_again);
            line = heap;
            capacity = needed;
        } else {
            body = static_cast<int>(capacity - 2) - head; // keep the truncated text
        }
    }
    va_end(args_again);

    size_t length = static_cast<size_t>(head) + static_cast<size_t>(body);
    if (length > capacity - 2) {
        length = capacity - 2;
    }
    line[length++] = '\n';

    EnterCriticalSection(&state.lock);
    WriteAll(state.console, line, length);
    WriteAll(state.file, line, length);
    LeaveCriticalSection(&state.lock);

    if (line != stack_buffer) {
        std::free(line);
    }
}

void Flush() {
    State& state = GetState();
    EnterCriticalSection(&state.lock);
    if (state.file != INVALID_HANDLE_VALUE) {
        FlushFileBuffers(state.file);
    }
    LeaveCriticalSection(&state.lock);
}

} // namespace Log
