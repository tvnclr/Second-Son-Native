// SPDX-License-Identifier: GPL-3.0-or-later
#include "gpu/pipeline_list.h"

#include <windows.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <map>
#include <unordered_set>

#include "core/runtime.h"

namespace Gpu::PipelineList {
namespace {

constexpr u32 kMagic = 0x504E5353; // "SSNP"
constexpr size_t kHeader = 8;
constexpr size_t kMostRecord = 0xFFFF;

struct Writer {
    std::vector<u8> out;
    void U8(u8 value) { out.push_back(value); }
    void U32(u32 value) {
        for (u32 i = 0; i < 4; ++i) {
            out.push_back(static_cast<u8>(value >> (8 * i)));
        }
    }
    void U64(u64 value) {
        U32(static_cast<u32>(value));
        U32(static_cast<u32>(value >> 32));
    }
};

struct Reader {
    const u8* at;
    const u8* end;
    bool ok = true;
    bool Take(void* out, size_t bytes) {
        if (!ok || static_cast<size_t>(end - at) < bytes) {
            ok = false;
            std::memset(out, 0, bytes);
            return false;
        }
        std::memcpy(out, at, bytes); // little-endian, as the writer puts them
        at += bytes;
        return true;
    }
    u8 U8() {
        u8 value;
        Take(&value, 1);
        return value;
    }
    u32 U32() {
        u32 value;
        Take(&value, 4);
        return value;
    }
    u64 U64() {
        u64 value;
        Take(&value, 8);
        return value;
    }
};

bool ReadFileBytes(const std::wstring& path, std::vector<u8>* out) {
    const HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                                    FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        return false;
    }
    LARGE_INTEGER size{};
    bool ok = GetFileSizeEx(file, &size) && size.QuadPart >= 0 && size.QuadPart < (1ll << 31);
    if (ok) {
        out->resize(static_cast<size_t>(size.QuadPart));
        DWORD read = 0;
        ok = out->empty() || (ReadFile(file, out->data(), static_cast<DWORD>(out->size()), &read, nullptr) &&
                              read == out->size());
    }
    CloseHandle(file);
    return ok;
}

std::vector<u8> Header() {
    Writer w;
    w.U32(kMagic);
    w.U32(kVersion);
    return w.out;
}

void AddRecord(std::vector<u8>* out, const std::vector<u8>& record) {
    out->push_back(static_cast<u8>(record.size()));
    out->push_back(static_cast<u8>(record.size() >> 8));
    out->insert(out->end(), record.begin(), record.end());
}

} // namespace

std::wstring PlayerFolder() { return Config::Get().user_dir + L"\\gpu"; }

std::wstring PlayerListPath() { return PlayerFolder() + L"\\pipelines.bin"; }

std::wstring ShippedListPath() {
    std::vector<std::wstring> places{Config::Get().root_dir + L"\\assets\\pipelines.bin"};
    wchar_t program[MAX_PATH] = {};
    if (GetModuleFileNameW(nullptr, program, MAX_PATH) != 0) {
        const std::wstring path = program;
        places.push_back(path.substr(0, path.find_last_of(L"\\/")) + L"\\assets\\pipelines.bin");
    }
    for (const std::wstring& place : places) {
        if (GetFileAttributesW(place.c_str()) != INVALID_FILE_ATTRIBUTES) {
            return place;
        }
    }
    return {};
}

u64 CodeHash(const u8* bytes, size_t count) {
    u64 hash = 0xCBF29CE484222325ull;
    for (size_t i = 0; i < count; ++i) {
        hash = (hash ^ bytes[i]) * 0x100000001B3ull;
    }
    return hash;
}

// The recipe's bytes: flags, topology, write mask; a byte of colour targets and, for each, its
// format and blend register; the vertex part (address, code, size, call register, routine
// address, code and words, then a byte of buffers with two words each, 0xFF when their formats
// are not built in, and a byte of texture kinds with the kinds); then, with a pixel program,
// its address, code and size, a mask of the attributes it reads with their input words, the
// eight state words, and a byte of texture kinds (up to the last one that is not "none") with them.
std::vector<u8> Encode(const Recipe& r) {
    Writer w;
    w.U32(r.flags | (r.has_pixel ? 0x100u : 0));
    w.U32(r.topology);
    w.U32(r.write_mask);
    u8 targets = 0;
    for (u32 n = 0; n < 8; ++n) {
        targets |= r.formats[n] != 0 || r.blend[n] != 0 ? static_cast<u8>(1u << n) : 0;
    }
    w.U8(targets);
    for (u32 n = 0; n < 8; ++n) {
        if ((targets & (1u << n)) != 0) {
            w.U32(r.formats[n]);
            w.U32(r.blend[n]);
        }
    }
    const VertexPart& v = r.vertex;
    w.U64(v.address);
    w.U64(v.code);
    w.U32(v.bytes);
    w.U32(static_cast<u32>(v.call_register));
    w.U64(v.routine_address);
    w.U64(v.routine_code);
    w.U32(v.routine_words);
    w.U8(v.formats_known ? static_cast<u8>(v.buffers.size() / 2) : 0xFF);
    if (v.formats_known) {
        for (const u32 word : v.buffers) {
            w.U32(word);
        }
    }
    w.U8(static_cast<u8>(v.kinds.size()));
    for (const u8 kind : v.kinds) {
        w.U8(kind);
    }
    if (r.has_pixel) {
        const PixelPart& p = r.pixel;
        w.U64(p.address);
        w.U64(p.code);
        w.U32(p.bytes);
        u32 inputs = 0;
        for (u32 n = 0; n < 32; ++n) {
            inputs |= p.input_control[n] != 0 ? 1u << n : 0;
        }
        w.U32(inputs);
        for (u32 n = 0; n < 32; ++n) {
            if ((inputs & (1u << n)) != 0) {
                w.U32(p.input_control[n]);
            }
        }
        for (const u32 word : {p.input_layout, p.export_formats, p.targets, p.sampler_degamma, p.early_tests,
                               p.dual_source, p.linear_attributes, p.whole_attributes}) {
            w.U32(word);
        }
        u8 kinds = 32;
        while (kinds > 0 && p.texture_kind[kinds - 1] == 0) {
            --kinds;
        }
        w.U8(kinds);
        for (u32 i = 0; i < kinds; ++i) {
            w.U8(p.texture_kind[i]);
        }
    }
    return w.out;
}

bool Decode(const u8* data, size_t bytes, Recipe* out) {
    Reader in{data, data + bytes};
    Recipe r;
    const u32 flags = in.U32();
    r.flags = flags & 0xFF;
    r.has_pixel = (flags & 0x100) != 0;
    r.topology = in.U32();
    r.write_mask = in.U32();
    const u8 targets = in.U8();
    for (u32 n = 0; n < 8; ++n) {
        if ((targets & (1u << n)) != 0) {
            r.formats[n] = in.U32();
            r.blend[n] = in.U32();
        }
    }
    VertexPart& v = r.vertex;
    v.address = in.U64();
    v.code = in.U64();
    v.bytes = in.U32();
    v.call_register = static_cast<s32>(in.U32());
    v.routine_address = in.U64();
    v.routine_code = in.U64();
    v.routine_words = in.U32();
    const u8 buffers = in.U8();
    v.formats_known = buffers != 0xFF;
    if (v.formats_known) {
        v.buffers.resize(2u * buffers);
        for (u32& word : v.buffers) {
            word = in.U32();
        }
    }
    v.kinds.resize(in.U8());
    for (u8& kind : v.kinds) {
        kind = in.U8();
    }
    if (r.has_pixel) {
        PixelPart& p = r.pixel;
        p.address = in.U64();
        p.code = in.U64();
        p.bytes = in.U32();
        const u32 inputs = in.U32();
        for (u32 n = 0; n < 32; ++n) {
            p.input_control[n] = (inputs & (1u << n)) != 0 ? in.U32() : 0;
        }
        for (u32* word : {&p.input_layout, &p.export_formats, &p.targets, &p.sampler_degamma, &p.early_tests,
                          &p.dual_source, &p.linear_attributes, &p.whole_attributes}) {
            *word = in.U32();
        }
        const u8 kinds = in.U8();
        if (kinds > 32) {
            return false;
        }
        for (u32 i = 0; i < kinds; ++i) {
            p.texture_kind[i] = in.U8();
        }
    }
    if (!in.ok || in.at != in.end || v.bytes == 0 || v.kinds.size() > 32) {
        return false;
    }
    *out = std::move(r);
    return true;
}

bool Read(const std::wstring& path, std::vector<std::vector<u8>>* records, std::string* why) {
    std::vector<u8> file;
    if (!ReadFileBytes(path, &file)) {
        *why = "not there";
        return false;
    }
    u32 head[2] = {};
    if (file.size() < kHeader) {
        *why = "too short";
        return false;
    }
    std::memcpy(head, file.data(), sizeof(head));
    if (head[0] != kMagic) {
        *why = "not a list of pipelines";
        return false;
    }
    if (head[1] != kVersion) {
        char text[96];
        std::snprintf(text, sizeof(text), "a list of version %u (this build reads version %u)", head[1], kVersion);
        *why = text;
        return false;
    }
    std::unordered_set<u64> seen;
    size_t at = kHeader;
    while (file.size() - at >= 2) {
        const size_t length = file[at] | (static_cast<size_t>(file[at + 1]) << 8);
        if (file.size() - at - 2 < length) {
            break; // cut short (a run that ended while writing)
        }
        std::vector<u8> record(file.begin() + static_cast<std::ptrdiff_t>(at + 2),
                               file.begin() + static_cast<std::ptrdiff_t>(at + 2 + length));
        at += 2 + length;
        if (seen.insert(Id(record)).second) {
            records->push_back(std::move(record));
        }
    }
    return true;
}

bool Append(const std::wstring& path, const std::vector<std::vector<u8>>& records) {
    std::error_code ignored;
    std::filesystem::create_directories(std::filesystem::path(path).parent_path(), ignored);
    const HANDLE file = CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ, nullptr, OPEN_ALWAYS,
                                    FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        return false;
    }
    LARGE_INTEGER size{};
    std::vector<u8> bytes;
    if (!GetFileSizeEx(file, &size) || size.QuadPart == 0) {
        bytes = Header();
        size.QuadPart = 0;
    } else {
        // A record cut short (a run that ended while writing) is cut off before more go after it:
        // otherwise Read stops there and every later record would be lost at each start, added
        // again and the file would grow (review of 21/11/2026).
        std::vector<u8> old(static_cast<size_t>(size.QuadPart));
        DWORD got = 0;
        u64 whole_end = static_cast<u64>(size.QuadPart);
        if (ReadFile(file, old.data(), static_cast<DWORD>(old.size()), &got, nullptr) && got == old.size() &&
            old.size() >= kHeader) {
            size_t at = kHeader;
            while (old.size() - at >= 2) {
                const size_t length = old[at] | (static_cast<size_t>(old[at + 1]) << 8);
                if (old.size() - at - 2 < length) {
                    break;
                }
                at += 2 + length;
            }
            whole_end = at;
        }
        LARGE_INTEGER end{};
        end.QuadPart = static_cast<LONGLONG>(whole_end);
        if (!SetFilePointerEx(file, end, nullptr, FILE_BEGIN) || !SetEndOfFile(file)) {
            CloseHandle(file);
            return false;
        }
    }
    for (const std::vector<u8>& record : records) {
        if (record.size() <= kMostRecord) {
            AddRecord(&bytes, record);
        }
    }
    DWORD written = 0;
    const bool whole = WriteFile(file, bytes.data(), static_cast<DWORD>(bytes.size()), &written, nullptr) &&
                       written == bytes.size();
    CloseHandle(file);
    return whole;
}

int Merge(const std::wstring& to) {
    const std::wstring from = PlayerListPath();
    std::vector<std::vector<u8>> mine, shipped;
    std::string why;
    if (!Read(from, &mine, &why)) {
        std::printf("pipeline list: %ls cannot be read (%s)\n", from.c_str(), why.c_str());
        return 1;
    }
    const bool had = Read(to, &shipped, &why);
    if (!had && GetFileAttributesW(to.c_str()) != INVALID_FILE_ATTRIBUTES) {
        std::printf("pipeline list: %ls is there but cannot be read (%s): left as it is\n", to.c_str(), why.c_str());
        return 1;
    }
    std::map<u64, const std::vector<u8>*> all;
    u32 bad = 0;
    size_t before = 0;
    for (const auto* list : {&shipped, &mine}) {
        if (list == &mine) {
            before = all.size();
        }
        for (const std::vector<u8>& record : *list) {
            Recipe recipe;
            if (!Decode(record.data(), record.size(), &recipe)) {
                ++bad;
                continue;
            }
            all.emplace(Id(record), &record);
        }
    }
    std::vector<u8> bytes = Header();
    for (const auto& [id, record] : all) {
        AddRecord(&bytes, *record);
    }
    std::error_code ignored;
    std::filesystem::create_directories(std::filesystem::path(to).parent_path(), ignored);
    const std::wstring partial = to + L".part";
    const HANDLE file = CreateFileW(partial.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL,
                                    nullptr);
    DWORD written = 0;
    const bool whole = file != INVALID_HANDLE_VALUE &&
                       WriteFile(file, bytes.data(), static_cast<DWORD>(bytes.size()), &written, nullptr) &&
                       written == bytes.size();
    if (file != INVALID_HANDLE_VALUE) {
        CloseHandle(file);
    }
    if (!whole || !MoveFileExW(partial.c_str(), to.c_str(), MOVEFILE_REPLACE_EXISTING)) {
        std::printf("pipeline list: %ls could not be written\n", to.c_str());
        return 1;
    }
    std::printf("pipeline list: %zu recipes in %ls (%zu were there, %zu in %ls, %zu new; %u could not be read), "
                "%zu bytes\n",
                all.size(), to.c_str(), before, mine.size(), from.c_str(), all.size() - before, bad,
                bytes.size());
    return 0;
}

} // namespace Gpu::PipelineList
