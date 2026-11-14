// SPDX-License-Identifier: GPL-3.0-or-later
//
// Test program of the loader package. Not part of ssn.exe. Build and run from the project root:
//
//   powershell -NoProfile -File tools\check.ps1 -Exe out\loader\test.exe src\tests\loader_test.cpp
//       src\loader\module_image.cpp src\loader\program_file.cpp src\loader\link_tables.cpp
//       src\loader\nid.cpp src\base\sha1.cpp
//   out\loader\test.exe            (optional argument: the project root, default ".")
//
// What it checks:
//   1. SHA-1 against published vectors and against Windows' own SHA-1 for many lengths.
//   2. ComputeNid against the three known pairs and against every named symbol of the census.
//   3. LoadModuleImage on the game's three program files (local\game-bin) against
//      local\analysis\census.json, which tools\selfdump.py generated from the same files:
//      segments, image size, entry, TLS template, symbol counts by kind, every imported and
//      exported symbol, relocation counts by type, needed files, module and library tables,
//      init / fini, parameter and unwind-table locations.
//   4. The files' own hash tables find every symbol under the key "NID#library#module" built from
//      what the loader returned.
//   5. The same files rebuilt as bare ELF give the same image as the SELF containers.
//   6. Damaged copies are refused with a message naming the broken part, and random damage never
//      crashes the reader or yields an image that points outside the file.
//
// The program brings its own Log functions (below) so that it does not depend on files of other
// packages; do not add src\base\log.cpp to the build line.

#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <windows.h>

#include <bcrypt.h>

#include "base/log.h"
#include "base/sha1.h"
#include "loader/file_formats.h"
#include "loader/image_parser.h"
#include "loader/link_tables.h"
#include "loader/module_image.h"

// ---- Log, local to this test ------------------------------------------------------------------

namespace {
bool g_log_muted = false;
int g_log_warnings = 0;
std::vector<std::string> g_log_lines; // everything at Info and above, while not muted
} // namespace

namespace Log {
void Init(const wchar_t*, Level) {}
void SetLevel(Level) {}
bool Enabled(Level level) {
    return level >= Level::Info;
}
void Write(Level level, const char* channel, const char* fmt, ...) {
    if (g_log_muted || level < Level::Info) {
        return;
    }
    char text[1024];
    va_list args;
    va_start(args, fmt);
    std::vsnprintf(text, sizeof(text), fmt, args);
    va_end(args);
    static constexpr const char* kLevels[] = {"trace", "debug", "info", "WARN", "ERROR"};
    char line[1200];
    std::snprintf(line, sizeof(line), "[%s] %s: %s", kLevels[static_cast<int>(level)], channel, text);
    g_log_lines.emplace_back(line);
    if (level >= Level::Warn) {
        ++g_log_warnings;
    }
}
void Flush() {}
} // namespace Log

namespace {

// ---- result bookkeeping -----------------------------------------------------------------------

int g_checks = 0;
int g_failures = 0;

__attribute__((format(printf, 2, 3))) bool Check(bool ok, const char* fmt, ...) {
    ++g_checks;
    if (!ok) {
        ++g_failures;
        char text[1024];
        va_list args;
        va_start(args, fmt);
        std::vsnprintf(text, sizeof(text), fmt, args);
        va_end(args);
        std::printf("  FAIL  %s\n", text);
    }
    return ok;
}

bool SameNumber(const char* file, const char* what, u64 got, u64 want) {
    return Check(got == want, "%s: %s: got 0x%llx, the census says 0x%llx", file, what,
                 static_cast<unsigned long long>(got), static_cast<unsigned long long>(want));
}

bool SameText(const char* file, const char* what, const std::string& got, const std::string& want) {
    return Check(got == want, "%s: %s: got '%s', the census says '%s'", file, what, got.c_str(),
                 want.c_str());
}

// ---- a minimal JSON reader, enough for census.json ---------------------------------------------

struct Json {
    enum class Kind { Null, Bool, Number, String, Array, Object };
    Kind kind = Kind::Null;
    bool boolean = false;
    double number = 0;
    std::string text;
    std::vector<Json> items;
    std::vector<std::pair<std::string, Json>> members;

    static const Json& Nothing() {
        static const Json nothing;
        return nothing;
    }
    const Json& operator[](std::string_view key) const {
        for (const auto& member : members) {
            if (member.first == key) {
                return member.second;
            }
        }
        return Nothing();
    }
    const Json& operator[](size_t index) const {
        return index < items.size() ? items[index] : Nothing();
    }
    bool IsNull() const { return kind == Kind::Null; }
    size_t Count() const { return items.size(); }
    // A count, or one of the census' hexadecimal strings ("0x1f", "-0x20").
    u64 Num() const {
        if (kind == Kind::Number) {
            return static_cast<u64>(static_cast<s64>(number));
        }
        if (kind == Kind::String && !text.empty()) {
            const bool negative = text[0] == '-';
            const u64 value = std::strtoull(text.c_str() + (negative ? 1 : 0), nullptr, 16);
            return negative ? static_cast<u64>(0) - value : value;
        }
        return 0;
    }
    const std::string& Str() const { return text; } // empty for null
};

class JsonParser {
public:
    explicit JsonParser(std::string_view source) : p_(source.data()), end_(source.data() + source.size()) {}

    bool Parse(Json* out) {
        *out = Value();
        Space();
        return ok_ && p_ == end_;
    }

private:
    void Space() {
        while (p_ < end_ && (*p_ == ' ' || *p_ == '\n' || *p_ == '\r' || *p_ == '\t')) {
            ++p_;
        }
    }
    bool Eat(char c) {
        Space();
        if (p_ < end_ && *p_ == c) {
            ++p_;
            return true;
        }
        return false;
    }
    bool Word(const char* word) {
        const size_t size = std::strlen(word);
        if (static_cast<size_t>(end_ - p_) >= size && std::memcmp(p_, word, size) == 0) {
            p_ += size;
            return true;
        }
        return false;
    }
    std::string String() {
        std::string text;
        // p_ is just past the opening quote
        while (p_ < end_ && *p_ != '"') {
            char c = *p_++;
            if (c != '\\') {
                text.push_back(c);
                continue;
            }
            if (p_ >= end_) {
                break;
            }
            c = *p_++;
            switch (c) {
            case 'n': text.push_back('\n'); break;
            case 't': text.push_back('\t'); break;
            case 'r': text.push_back('\r'); break;
            case 'b': text.push_back('\b'); break;
            case 'f': text.push_back('\f'); break;
            case 'u': {
                unsigned code = 0;
                for (int i = 0; i < 4 && p_ < end_; ++i) {
                    const char h = *p_++;
                    code = code * 16 + static_cast<unsigned>(h <= '9' ? h - '0' : (h | 0x20) - 'a' + 10);
                }
                if (code < 0x80) {
                    text.push_back(static_cast<char>(code));
                } else if (code < 0x800) {
                    text.push_back(static_cast<char>(0xC0 | (code >> 6)));
                    text.push_back(static_cast<char>(0x80 | (code & 0x3F)));
                } else {
                    text.push_back(static_cast<char>(0xE0 | (code >> 12)));
                    text.push_back(static_cast<char>(0x80 | ((code >> 6) & 0x3F)));
                    text.push_back(static_cast<char>(0x80 | (code & 0x3F)));
                }
                break;
            }
            default: text.push_back(c); break; // \" \\ \/
            }
        }
        if (p_ < end_) {
            ++p_; // closing quote
        } else {
            ok_ = false;
        }
        return text;
    }
    Json Value() {
        Json value;
        Space();
        if (p_ >= end_) {
            ok_ = false;
            return value;
        }
        if (*p_ == '{') {
            ++p_;
            value.kind = Json::Kind::Object;
            if (Eat('}')) {
                return value;
            }
            do {
                if (!Eat('"')) {
                    ok_ = false;
                    return value;
                }
                std::string key = String();
                if (!Eat(':')) {
                    ok_ = false;
                    return value;
                }
                value.members.emplace_back(std::move(key), Value());
            } while (ok_ && Eat(','));
            if (!Eat('}')) {
                ok_ = false;
            }
        } else if (*p_ == '[') {
            ++p_;
            value.kind = Json::Kind::Array;
            if (Eat(']')) {
                return value;
            }
            do {
                value.items.push_back(Value());
            } while (ok_ && Eat(','));
            if (!Eat(']')) {
                ok_ = false;
            }
        } else if (*p_ == '"') {
            ++p_;
            value.kind = Json::Kind::String;
            value.text = String();
        } else if (Word("true")) {
            value.kind = Json::Kind::Bool;
            value.boolean = true;
        } else if (Word("false")) {
            value.kind = Json::Kind::Bool;
        } else if (Word("null")) {
            // stays Null
        } else {
            char* after = nullptr;
            value.kind = Json::Kind::Number;
            value.number = std::strtod(p_, &after);
            if (after == p_ || after > end_) {
                ok_ = false;
            } else {
                p_ = after;
            }
        }
        return value;
    }

    const char* p_;
    const char* end_;
    bool ok_ = true;
};

bool ReadTextFile(const std::wstring& path, std::string* out) {
    std::ifstream in(path.c_str(), std::ios::binary);
    if (!in) {
        return false;
    }
    std::ostringstream buffer;
    buffer << in.rdbuf();
    *out = buffer.str();
    return true;
}

// ---- 1. SHA-1 -----------------------------------------------------------------------------------

bool SystemSha1(const u8* data, size_t size, Sha1::Digest* out) {
    BCRYPT_ALG_HANDLE algorithm = nullptr;
    if (BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA1_ALGORITHM, nullptr, 0) != 0) {
        return false;
    }
    BCRYPT_HASH_HANDLE hash = nullptr;
    bool ok = BCryptCreateHash(algorithm, &hash, nullptr, 0, nullptr, 0, 0) == 0;
    ok = ok && BCryptHashData(hash, const_cast<PUCHAR>(data), static_cast<ULONG>(size), 0) == 0;
    ok = ok && BCryptFinishHash(hash, out->data(), static_cast<ULONG>(out->size()), 0) == 0;
    if (hash != nullptr) {
        BCryptDestroyHash(hash);
    }
    BCryptCloseAlgorithmProvider(algorithm, 0);
    return ok;
}

u64 g_random_state = 0x9E3779B97F4A7C15ull;
u64 Random() { // xorshift64*, fixed seed: the test is repeatable
    g_random_state ^= g_random_state >> 12;
    g_random_state ^= g_random_state << 25;
    g_random_state ^= g_random_state >> 27;
    return g_random_state * 0x2545F4914F6CDD1Dull;
}

void TestSha1() {
    std::printf("SHA-1\n");
    const int failures_before = g_failures;
    struct Vector {
        const char* message;
        const char* digest;
    };
    static const Vector kVectors[] = {
        {"", "da39a3ee5e6b4b0d3255bfef95601890afd80709"},
        {"abc", "a9993e364706816aba3e25717850c26c9cd0d89d"},
        {"abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq",
         "84983e441c3bd26ebaae4aa1f95129e5e54670f1"},
        {"abcdefghbcdefghicdefghijdefghijkefghijklfghijklmghijklmnhijklmnoijklmnopjklmnopqklmnopqrlm"
         "nopqrsmnopqrstnopqrstu",
         "a49b2446a02c645bf419f995b67091253a04a259"},
        {"The quick brown fox jumps over the lazy dog", "2fd4e1c67a2d28fced849ee1bb76e7391b93eb12"},
    };
    for (const Vector& vector : kVectors) {
        const std::string got = Sha1::ToHex(Sha1::Compute(vector.message, std::strlen(vector.message)));
        Check(got == vector.digest, "SHA-1 of '%.20s...': got %s, expected %s", vector.message,
              got.c_str(), vector.digest);
    }

    // One million 'a', fed in uneven pieces.
    {
        Sha1::Hasher hasher;
        const std::string block(977, 'a');
        size_t left = 1000000;
        while (left != 0) {
            const size_t piece = left < block.size() ? left : block.size();
            hasher.Update(block.data(), piece);
            left -= piece;
        }
        const std::string got = Sha1::ToHex(hasher.Finish());
        Check(got == "34aa973cd4c4daa4f61eeb2bdbad27316534016f", "SHA-1 of a million 'a': got %s", got.c_str());
    }

    // Every length from 0 to 300 (all padding cases) and some long ones, against Windows; once
    // in one piece and once split at random places.
    std::vector<u8> data(70000);
    for (u8& byte : data) {
        byte = static_cast<u8>(Random());
    }
    int compared = 0;
    bool system_available = true;
    std::vector<size_t> lengths;
    for (size_t length = 0; length <= 300; ++length) {
        lengths.push_back(length);
    }
    for (const size_t length : {size_t{511}, size_t{512}, size_t{513}, size_t{4096}, size_t{65535}, size_t{70000}}) {
        lengths.push_back(length);
    }
    for (const size_t length : lengths) {
        Sha1::Digest expected;
        if (!SystemSha1(data.data(), length, &expected)) {
            system_available = false;
            break;
        }
        const Sha1::Digest whole = Sha1::Compute(data.data(), length);
        Sha1::Hasher hasher;
        size_t fed = 0;
        while (fed < length) {
            size_t piece = 1 + static_cast<size_t>(Random() % 97);
            piece = piece < length - fed ? piece : length - fed;
            hasher.Update(data.data() + fed, piece);
            fed += piece;
        }
        const Sha1::Digest pieces = hasher.Finish();
        Check(whole == expected, "SHA-1 of %zu random bytes differs from Windows' SHA-1", length);
        Check(pieces == expected, "SHA-1 of %zu random bytes fed in pieces differs from Windows' SHA-1", length);
        ++compared;
    }
    Check(system_available, "Windows' SHA-1 (bcrypt) could not be used as a reference");
    std::printf("  %zu published vectors, a million 'a', %d lengths against Windows' SHA-1: %s\n",
                std::size(kVectors), compared, g_failures == failures_before ? "all equal" : "DIFFERENCES");
}

// ---- 2. NIDs ------------------------------------------------------------------------------------

void TestKnownNids() {
    std::printf("ComputeNid\n");
    static const std::pair<const char*, const char*> kPairs[] = {
        {"module_start", "BaOKcng8g88"},
        {"module_stop", "KpDMrPHvt3Q"},
        {"sceKernelUsleep", "1jfXLRVzisc"},
    };
    for (const auto& [name, nid] : kPairs) {
        const std::string got = Loader::ComputeNid(name);
        Check(got == nid, "ComputeNid(%s): got %s, expected %s", name, got.c_str(), nid);
        std::printf("  %-16s -> %s  %s\n", name, got.c_str(), got == nid ? "ok" : "WRONG");
    }
}

// Every symbol of the census that has a name: the NID in the game's files must be the NID of
// that name.
void TestCensusNids(const Json& census) {
    int named = 0;
    int equal = 0;
    for (const Json& file : census["files"].items) {
        for (const char* list : {"imports", "exports"}) {
            for (const Json& symbol : file["symbols"][list].items) {
                if (symbol["name"].IsNull()) {
                    continue;
                }
                ++named;
                equal += Loader::ComputeNid(symbol["name"].Str()) == symbol["nid"].Str();
            }
        }
    }
    Check(named > 0 && equal == named, "ComputeNid over the census names: %d of %d equal", equal, named);
    std::printf("  names of the census (imports and exports of the three files): %d of %d give the NID stored in the file\n",
                equal, named);
}

// ---- 3. census comparison -----------------------------------------------------------------------

const char* TypeText(Loader::SymbolType type) {
    switch (type) {
    case Loader::SymbolType::None: return "NOTYPE";
    case Loader::SymbolType::Object: return "OBJECT";
    case Loader::SymbolType::Function: return "FUNC";
    case Loader::SymbolType::Tls: return "TLS";
    default: return "other";
    }
}

const char* BindText(Loader::SymbolBind bind) {
    switch (bind) {
    case Loader::SymbolBind::Local: return "LOCAL";
    case Loader::SymbolBind::Global: return "GLOBAL";
    case Loader::SymbolBind::Weak: return "WEAK";
    default: return "other";
    }
}

std::string FlagsText(u32 flags) {
    std::string text;
    text += (flags & Loader::kPfRead) ? 'R' : '-';
    text += (flags & Loader::kPfWrite) ? 'W' : '-';
    text += (flags & Loader::kPfExec) ? 'X' : '-';
    return text;
}

struct KindCounts {
    u64 total = 0, functions = 0, objects = 0, tls = 0, other = 0, weak = 0;
};

void CompareCounts(const char* file, const char* what, const KindCounts& got, const Json& want) {
    char label[64];
    const std::pair<const char*, u64> fields[] = {
        {"total", got.total}, {"functions", got.functions}, {"objects", got.objects},
        {"tls", got.tls},     {"other", got.other},         {"weak", got.weak},
    };
    for (const auto& [name, value] : fields) {
        std::snprintf(label, sizeof(label), "%s, %s", what, name);
        SameNumber(file, label, value, want[name].Num());
    }
}

// Compares one symbol list of the census ("imports" or "exports") with the loaded symbols.
// Returns how many symbols were equal in every compared field.
int CompareSymbols(const char* file, const Loader::ModuleImage& image, const Json& list, bool defined) {
    int equal = 0;
    int reported = 0;
    for (const Json& want : list.items) {
        const u64 index = want["index"].Num();
        if (index >= image.symbols.size()) {
            Check(false, "%s: census symbol %llu is beyond the loaded table (%zu)", file,
                  static_cast<unsigned long long>(index), image.symbols.size());
            continue;
        }
        const Loader::Symbol& got = image.symbols[index];
        const bool same = got.nid == want["nid"].Str() && got.library == want["library"].Str() &&
                          got.module == want["module"].Str() && got.defined == defined &&
                          want["type"].Str() == TypeText(got.type) &&
                          want["bind"].Str() == BindText(got.bind) &&
                          got.value == want["value"].Num() && got.size == want["size"].Num();
        equal += same;
        if (!same && reported++ < 5) {
            std::printf("  FAIL  %s: symbol %llu: got %s#%s#%s %s %s value 0x%llx size 0x%llx %s; census %s#%s#%s %s %s value %s size %s\n",
                        file, static_cast<unsigned long long>(index), got.nid.c_str(),
                        got.library.c_str(), got.module.c_str(), TypeText(got.type), BindText(got.bind),
                        static_cast<unsigned long long>(got.value), static_cast<unsigned long long>(got.size),
                        got.defined ? "defined" : "undefined", want["nid"].Str().c_str(),
                        want["library"].Str().c_str(), want["module"].Str().c_str(),
                        want["type"].Str().c_str(), want["bind"].Str().c_str(),
                        want["value"].Str().c_str(), want["size"].Str().c_str());
        }
    }
    return equal;
}

void CompareRelocations(const char* file, const char* table_name, const std::vector<Loader::Reloc>& got,
                        const Json& want) {
    char label[96];
    std::snprintf(label, sizeof(label), "%s: entries", table_name);
    SameNumber(file, label, got.size(), want["count"].Num());

    struct TypeStats {
        u64 count = 0, with_symbol = 0, nonzero_addend = 0;
    };
    std::map<u32, TypeStats> by_type;
    u64 lowest = ~0ull, highest = 0;
    for (const Loader::Reloc& reloc : got) {
        TypeStats& stats = by_type[reloc.type];
        ++stats.count;
        stats.with_symbol += reloc.symbol != 0;
        stats.nonzero_addend += reloc.addend != 0;
        lowest = reloc.offset < lowest ? reloc.offset : lowest;
        highest = reloc.offset > highest ? reloc.offset : highest;
    }
    std::snprintf(label, sizeof(label), "%s: distinct relocation types", table_name);
    SameNumber(file, label, by_type.size(), want["types"].Count());
    std::string summary;
    for (const Json& type : want["types"].items) {
        const u32 number = static_cast<u32>(type["type"].Num());
        const TypeStats stats = by_type.count(number) ? by_type[number] : TypeStats{};
        std::snprintf(label, sizeof(label), "%s: type %u (%s) count", table_name, number, type["type_name"].Str().c_str());
        SameNumber(file, label, stats.count, type["count"].Num());
        std::snprintf(label, sizeof(label), "%s: type %u with a symbol", table_name, number);
        SameNumber(file, label, stats.with_symbol, type["with_symbol"].Num());
        std::snprintf(label, sizeof(label), "%s: type %u with an addend", table_name, number);
        SameNumber(file, label, stats.nonzero_addend, type["nonzero_addend"].Num());
        char piece[96];
        std::snprintf(piece, sizeof(piece), "%s%s x %llu", summary.empty() ? "" : ", ",
                      type["type_name"].Str().c_str(), static_cast<unsigned long long>(stats.count));
        summary += piece;
    }
    if (!got.empty()) {
        std::snprintf(label, sizeof(label), "%s: lowest target", table_name);
        SameNumber(file, label, lowest, want["lowest_target"].Num());
        std::snprintf(label, sizeof(label), "%s: highest target", table_name);
        SameNumber(file, label, highest, want["highest_target"].Num());
    }
    std::printf("  %-7s %zu entries: %s\n", table_name, got.size(), summary.c_str());
}

std::string VersionText(const Loader::NamedId& id) {
    char text[16];
    std::snprintf(text, sizeof(text), "%u.%u", id.version_major, id.version_minor);
    return text;
}

void CompareWithCensus(const Loader::ModuleImage& image, const Json& want) {
    const char* file = image.file_name.c_str();
    const int failures_before = g_failures;
    const int checks_before = g_checks;
    std::printf("%s against the census\n", file);

    // Identity and image.
    SameNumber(file, "is_library", image.is_library, want["elf_header"]["type"].Num() == 0xFE18);
    SameNumber(file, "entry", image.entry, want["elf_header"]["entry"].Num());
    SameNumber(file, "image size", image.image_size, want["image"]["size"].Num());
    SameNumber(file, "file size", image.file.size(), want["file_size"].Num());

    // Segments.
    const Json& segments = want["image"]["segments"];
    SameNumber(file, "number of segments", image.segments.size(), segments.Count());
    for (size_t i = 0; i < image.segments.size() && i < segments.Count(); ++i) {
        const Loader::Segment& got = image.segments[i];
        const Json& seg = segments[i];
        char label[64];
        std::snprintf(label, sizeof(label), "segment %zu", i);
        const std::string where = label;
        SameText(file, (where + " type").c_str(),
                 got.type == Loader::kPtLoad ? "PT_LOAD" : got.type == Loader::kPtSceRelro ? "SCE_RELRO" : "?",
                 seg["type_name"].Str());
        SameText(file, (where + " flags").c_str(), FlagsText(got.flags), seg["flags"].Str());
        SameNumber(file, (where + " vaddr").c_str(), got.vaddr, seg["vaddr"].Num());
        SameNumber(file, (where + " memsz").c_str(), got.memsz, seg["memsz"].Num());
        SameNumber(file, (where + " filesz").c_str(), got.filesz, seg["filesz"].Num());
        SameNumber(file, (where + " data_offset").c_str(), got.data_offset, seg["file_pos"].Num());
        // The alignment is not in the census' image list; take it from the program header.
        const Json& ph = want["program_headers"][static_cast<size_t>(seg["segment"].Num())];
        SameNumber(file, (where + " align").c_str(), got.align, ph["align"].Num());
        Check(got.data_offset + got.filesz <= image.file.size(), "%s: %s: bytes outside the file", file, label);
    }
    std::printf("  image   size 0x%llx, entry 0x%llx, %zu segments\n",
                static_cast<unsigned long long>(image.image_size),
                static_cast<unsigned long long>(image.entry), image.segments.size());

    // TLS template.
    const Json& tls = want["tls"];
    SameNumber(file, "tls.present", image.tls.present, tls["present"].boolean);
    SameNumber(file, "tls.vaddr", image.tls.vaddr, tls["vaddr"].Num());
    SameNumber(file, "tls.filesz", image.tls.filesz, tls["filesz"].Num());
    SameNumber(file, "tls.memsz", image.tls.memsz, tls["memsz"].Num());
    SameNumber(file, "tls.align", image.tls.align, tls["align"].Num());
    std::printf("  tls     vaddr 0x%llx, file 0x%llx, memory 0x%llx, align 0x%llx\n",
                static_cast<unsigned long long>(image.tls.vaddr), static_cast<unsigned long long>(image.tls.filesz),
                static_cast<unsigned long long>(image.tls.memsz), static_cast<unsigned long long>(image.tls.align));

    // Symbols: counts by kind, then every import and export field by field.
    KindCounts imports, exports;
    u64 others = 0;
    for (const Loader::Symbol& symbol : image.symbols) {
        if (symbol.nid.empty()) {
            ++others;
            continue;
        }
        KindCounts& counts = symbol.defined ? exports : imports;
        ++counts.total;
        counts.functions += symbol.type == Loader::SymbolType::Function;
        counts.objects += symbol.type == Loader::SymbolType::Object;
        counts.tls += symbol.type == Loader::SymbolType::Tls;
        counts.other += symbol.type == Loader::SymbolType::None || symbol.type == Loader::SymbolType::Other;
        counts.weak += symbol.bind == Loader::SymbolBind::Weak;
    }
    const Json& counts = want["symbols"]["counts"];
    SameNumber(file, "symbol table entries", image.symbols.size(), counts["symbols"].Num());
    CompareCounts(file, "imports", imports, counts["imports"]);
    CompareCounts(file, "exports", exports, counts["exports"]);
    SameNumber(file, "symbols that are neither", others, counts["others"].Num());

    const Json& want_imports = want["symbols"]["imports"];
    const Json& want_exports = want["symbols"]["exports"];
    const int equal_imports = CompareSymbols(file, image, want_imports, false);
    const int equal_exports = CompareSymbols(file, image, want_exports, true);
    Check(equal_imports == static_cast<int>(want_imports.Count()), "%s: imports equal to the census: %d of %zu",
          file, equal_imports, want_imports.Count());
    Check(equal_exports == static_cast<int>(want_exports.Count()), "%s: exports equal to the census: %d of %zu",
          file, equal_exports, want_exports.Count());
    int plain_ok = 0;
    for (const Json& other : want["symbols"]["others"].items) {
        const u64 index = other["index"].Num();
        if (index < image.symbols.size()) {
            const Loader::Symbol& got = image.symbols[index];
            plain_ok += got.nid.empty() && got.library.empty() && got.module.empty() &&
                        got.defined == (other["shndx"].Num() != 0) && other["bind"].Str() == BindText(got.bind);
        }
    }
    Check(plain_ok == static_cast<int>(want["symbols"]["others"].Count()), "%s: symbols without a NID: %d of %zu as in the census",
          file, plain_ok, want["symbols"]["others"].Count());
    std::printf("  symbols %zu entries; imports %llu (func %llu, object %llu, tls %llu), exports %llu (func %llu, object %llu, tls %llu, weak %llu), others %llu\n",
                image.symbols.size(), (unsigned long long)imports.total, (unsigned long long)imports.functions,
                (unsigned long long)imports.objects, (unsigned long long)imports.tls, (unsigned long long)exports.total,
                (unsigned long long)exports.functions, (unsigned long long)exports.objects, (unsigned long long)exports.tls,
                (unsigned long long)exports.weak, (unsigned long long)others);
    std::printf("  imports (NID, library, module, type, binding, value, size) equal to the census: %d of %zu\n",
                equal_imports, want_imports.Count());
    std::printf("  exports (NID, library, module, type, binding, value, size) equal to the census: %d of %zu\n",
                equal_exports, want_exports.Count());

    // Relocations.
    CompareRelocations(file, "RELA", image.relocations, want["relocations"]["rela"]);
    CompareRelocations(file, "JMPREL", image.plt_relocations, want["relocations"]["jmprel"]);

    // Needed files, module table, library tables.
    const Json& needed = want["needed_files"];
    SameNumber(file, "needed files", image.needed_files.size(), needed.Count());
    for (size_t i = 0; i < image.needed_files.size() && i < needed.Count(); ++i) {
        SameText(file, "needed file", image.needed_files[i], needed[i].Str());
    }
    SameText(file, "module name", image.module_info.name, want["module"]["name"].Str());
    SameNumber(file, "module id", image.module_info.id, want["module"]["id"].Num());
    SameText(file, "module version", VersionText(image.module_info), want["module"]["version"].Str());
    const Json& modules = want["needed_modules"];
    SameNumber(file, "needed modules", image.needed_modules.size(), modules.Count());
    for (size_t i = 0; i < image.needed_modules.size() && i < modules.Count(); ++i) {
        SameText(file, "needed module name", image.needed_modules[i].name, modules[i]["name"].Str());
        SameNumber(file, "needed module id", image.needed_modules[i].id, modules[i]["id"].Num());
        SameText(file, "needed module version", VersionText(image.needed_modules[i]), modules[i]["version"].Str());
    }
    // The census lists import and export libraries together, sorted by id.
    size_t import_index = 0, export_index = 0;
    for (const Json& library : want["libraries"].items) {
        const bool is_import = library["kind"].Str() == "import";
        const std::vector<Loader::NamedId>& table = is_import ? image.import_libraries : image.export_libraries;
        size_t& next = is_import ? import_index : export_index;
        const Loader::NamedId* got = nullptr;
        for (const Loader::NamedId& candidate : table) {
            if (candidate.id == library["id"].Num()) {
                got = &candidate;
            }
        }
        ++next;
        if (!Check(got != nullptr, "%s: %s library '%s' (id %llu) is missing", file, library["kind"].Str().c_str(),
                   library["name"].Str().c_str(), static_cast<unsigned long long>(library["id"].Num()))) {
            continue;
        }
        SameText(file, "library name", got->name, library["name"].Str());
        // One 16-bit version in the file: minor is its low byte, major its high byte.
        SameNumber(file, "library version", (static_cast<u64>(got->version_major) << 8) | got->version_minor,
                   library["version"].Num());
    }
    SameNumber(file, "import libraries", image.import_libraries.size(), import_index);
    SameNumber(file, "export libraries", image.export_libraries.size(), export_index);
    std::printf("  tables  module '%s' %s, %zu needed files, %zu needed modules, %zu import libraries, %zu export libraries\n",
                image.module_info.name.c_str(), VersionText(image.module_info).c_str(), image.needed_files.size(),
                image.needed_modules.size(), image.import_libraries.size(), image.export_libraries.size());

    // Init / fini and the arrays.
    const Json& init_fini = want["init_fini"];
    SameNumber(file, "init", image.init, init_fini["init"].Num());
    SameNumber(file, "fini", image.fini, init_fini["fini"].Num());
    SameNumber(file, "preinit_array", image.preinit_array, init_fini["preinit_array"]["vaddr"].Num());
    SameNumber(file, "preinit_array_size", image.preinit_array_size, init_fini["preinit_array"]["size"].Num());
    SameNumber(file, "init_array", image.init_array, init_fini["init_array"]["vaddr"].Num());
    SameNumber(file, "init_array_size", image.init_array_size, init_fini["init_array"]["size"].Num());
    SameNumber(file, "fini_array", image.fini_array, init_fini["fini_array"]["vaddr"].Num());
    SameNumber(file, "fini_array_size", image.fini_array_size, init_fini["fini_array"]["size"].Num());
    std::printf("  init    0x%llx, fini 0x%llx, preinit array 0x%llx + 0x%llx, init array 0x%llx + 0x%llx, fini array 0x%llx + 0x%llx\n",
                (unsigned long long)image.init, (unsigned long long)image.fini, (unsigned long long)image.preinit_array,
                (unsigned long long)image.preinit_array_size, (unsigned long long)image.init_array,
                (unsigned long long)image.init_array_size, (unsigned long long)image.fini_array,
                (unsigned long long)image.fini_array_size);

    // Parameter segment, unwind table, PLT GOT.
    const Json& param = want["param"];
    const bool is_proc_param = param["kind"].Str() == "SCE_PROCPARAM";
    const bool is_module_param = param["kind"].Str() == "SCE_MODULEPARAM";
    SameNumber(file, "proc_param", image.proc_param, is_proc_param ? param["vaddr"].Num() : 0);
    SameNumber(file, "proc_param_size", image.proc_param_size, is_proc_param ? param["size"].Num() : 0);
    SameNumber(file, "module_param", image.module_param, is_module_param ? param["vaddr"].Num() : 0);
    SameNumber(file, "module_param_size", image.module_param_size, is_module_param ? param["size"].Num() : 0);
    SameNumber(file, "eh_frame_hdr", image.eh_frame_hdr, want["eh_frame"]["hdr_vaddr"].Num());
    SameNumber(file, "eh_frame_hdr_size", image.eh_frame_hdr_size, want["eh_frame"]["hdr_size"].Num());
    SameNumber(file, "pltgot", image.pltgot, want["dynamic"]["pltgot_vaddr"].Num());
    std::printf("  params  proc param 0x%llx + 0x%llx, module param 0x%llx + 0x%llx, eh_frame_hdr 0x%llx + 0x%llx, pltgot 0x%llx\n",
                (unsigned long long)image.proc_param, (unsigned long long)image.proc_param_size,
                (unsigned long long)image.module_param, (unsigned long long)image.module_param_size,
                (unsigned long long)image.eh_frame_hdr, (unsigned long long)image.eh_frame_hdr_size,
                (unsigned long long)image.pltgot);

    std::printf("  result  %d comparisons, %d differences\n", g_checks - checks_before, g_failures - failures_before);
}

// ---- 4. the file's own hash table ----------------------------------------------------------------

// Looks every NID symbol up in DT_SCE_HASH with the key "NID#library#module" made of the names the
// loader returned. The table's position comes from the census, not from the loader.
void TestHashTable(const Loader::ModuleImage& image, const Json& want) {
    const char* file = image.file_name.c_str();
    const Json& hash = want["dynamic"]["tables"]["hash"];
    const u64 position = hash["file_pos"].Num();
    const u64 size = hash["size"].Num();
    if (!Check(position + size <= image.file.size() && size >= 8, "%s: hash table position from the census", file)) {
        return;
    }
    const u8* table = image.file.data() + position;
    u32 nbucket = 0, nchain = 0;
    std::memcpy(&nbucket, table, 4);
    std::memcpy(&nchain, table + 4, 4);
    if (!Check(nbucket != 0 && 8 + 4ull * (nbucket + static_cast<u64>(nchain)) <= size, "%s: hash table shape", file)) {
        return;
    }
    const auto word = [&](u64 index) {
        u32 value = 0;
        std::memcpy(&value, table + 8 + 4 * index, 4);
        return value;
    };
    const auto reaches = [&](const std::string& key, u64 index) {
        u32 guard = 0;
        for (u32 at = word(Loader::ElfHash(key) % nbucket); at != 0 && at < nchain && guard <= nchain;
             at = word(nbucket + at), ++guard) {
            if (at == index) {
                return true;
            }
        }
        return false;
    };
    int tried = 0, found = 0;
    for (u32 i = 0; i < image.symbols.size(); ++i) {
        const Loader::Symbol& symbol = image.symbols[i];
        if (symbol.nid.empty()) {
            continue;
        }
        ++tried;
        found += reaches(symbol.nid + "#" + symbol.library + "#" + symbol.module, i);
    }
    // The libraries also carry a few undefined symbols with an ordinary name instead of a NID
    // (libc.prx: __start__Ztext, __stop__Ztext; libSceFios2.prx: module_start, module_stop). The
    // table holds them under that name. Loader::Symbol has no field for it, so the name comes from
    // the census; the census counts them in its total.
    int plain_tried = 0, plain_found = 0;
    for (const Json& other : want["symbols"]["others"].items) {
        if (!other["raw_name"].Str().empty()) {
            ++plain_tried;
            plain_found += reaches(other["raw_name"].Str(), other["index"].Num());
        }
    }
    const u64 census_found = hash["found_hashing_nid_library_module_names"].Num();
    Check(found == tried && plain_found == plain_tried && static_cast<u64>(tried + plain_tried) == census_found,
          "%s: hash table lookups: %d of %d NID symbols and %d of %d plain names found (census: %llu in all)", file,
          found, tried, plain_found, plain_tried, static_cast<unsigned long long>(census_found));
    // How many relocations name a symbol that has no NID (the linker cannot resolve those by NID).
    u64 relocs_without_nid = 0;
    std::map<std::pair<u32, u32>, u64> by_type_and_symbol;
    for (const std::vector<Loader::Reloc>* relocs : {&image.relocations, &image.plt_relocations}) {
        for (const Loader::Reloc& reloc : *relocs) {
            if (reloc.symbol != 0 && reloc.symbol < image.symbols.size() && image.symbols[reloc.symbol].nid.empty()) {
                ++relocs_without_nid;
                ++by_type_and_symbol[{reloc.type, reloc.symbol}];
            }
        }
    }
    std::printf("  %-16s nbucket %u, nchain %u: %d of %d NID symbols and %d of %d plain names found through the "
                "file's hash table; %llu relocations name a symbol without a NID\n",
                file, nbucket, nchain, found, tried, plain_found, plain_tried,
                static_cast<unsigned long long>(relocs_without_nid));
    for (const auto& [key, count] : by_type_and_symbol) {
        std::printf("    relocation type %u naming symbol %u (no NID): %llu\n", key.first, key.second,
                    static_cast<unsigned long long>(count));
    }
}

// ---- 5. bare ELF --------------------------------------------------------------------------------

// Rebuilds the plain ELF a SELF container wraps: headers at 0, every program header's bytes at its
// ELF offset. Positions come from the census.
std::vector<u8> MakeBareElf(const std::vector<u8>& self, const Json& want) {
    const u64 elf_at = want["container"]["elf_header_at"].Num();
    const u64 headers_size = 0x40 + 0x38 * want["elf_header"]["phnum"].Num();
    u64 total = headers_size;
    for (const Json& ph : want["program_headers"].items) {
        if (!ph["file_pos"].IsNull()) {
            const u64 end = ph["elf_offset"].Num() + ph["filesz"].Num();
            total = end > total ? end : total;
        }
    }
    std::vector<u8> elf(total, 0);
    std::memcpy(elf.data(), self.data() + elf_at, headers_size);
    for (const Json& ph : want["program_headers"].items) {
        if (!ph["file_pos"].IsNull()) {
            std::memcpy(elf.data() + ph["elf_offset"].Num(), self.data() + ph["file_pos"].Num(), ph["filesz"].Num());
        }
    }
    return elf;
}

bool SameNamedIds(const std::vector<Loader::NamedId>& a, const std::vector<Loader::NamedId>& b) {
    if (a.size() != b.size()) {
        return false;
    }
    for (size_t i = 0; i < a.size(); ++i) {
        if (a[i].name != b[i].name || a[i].id != b[i].id || a[i].version_major != b[i].version_major ||
            a[i].version_minor != b[i].version_minor) {
            return false;
        }
    }
    return true;
}

bool SameRelocs(const std::vector<Loader::Reloc>& a, const std::vector<Loader::Reloc>& b) {
    if (a.size() != b.size()) {
        return false;
    }
    for (size_t i = 0; i < a.size(); ++i) {
        if (a[i].offset != b[i].offset || a[i].type != b[i].type || a[i].symbol != b[i].symbol ||
            a[i].addend != b[i].addend) {
            return false;
        }
    }
    return true;
}

// Everything except where the bytes are in the file.
const char* FirstDifference(const Loader::ModuleImage& a, const Loader::ModuleImage& b) {
    if (a.is_library != b.is_library || a.entry != b.entry || a.image_size != b.image_size) return "identity";
    if (a.segments.size() != b.segments.size()) return "segment count";
    for (size_t i = 0; i < a.segments.size(); ++i) {
        const Loader::Segment& x = a.segments[i];
        const Loader::Segment& y = b.segments[i];
        if (x.type != y.type || x.flags != y.flags || x.vaddr != y.vaddr || x.memsz != y.memsz ||
            x.filesz != y.filesz || x.align != y.align) return "segment";
        if (std::memcmp(a.file.data() + x.data_offset, b.file.data() + y.data_offset, x.filesz) != 0) return "segment bytes";
    }
    if (a.tls.present != b.tls.present || a.tls.vaddr != b.tls.vaddr || a.tls.filesz != b.tls.filesz ||
        a.tls.memsz != b.tls.memsz || a.tls.align != b.tls.align) return "tls";
    if (a.needed_files != b.needed_files) return "needed files";
    if (!SameNamedIds({a.module_info}, {b.module_info})) return "module info";
    if (!SameNamedIds(a.needed_modules, b.needed_modules)) return "needed modules";
    if (!SameNamedIds(a.import_libraries, b.import_libraries)) return "import libraries";
    if (!SameNamedIds(a.export_libraries, b.export_libraries)) return "export libraries";
    if (a.symbols.size() != b.symbols.size()) return "symbol count";
    for (size_t i = 0; i < a.symbols.size(); ++i) {
        const Loader::Symbol& x = a.symbols[i];
        const Loader::Symbol& y = b.symbols[i];
        if (x.nid != y.nid || x.library != y.library || x.module != y.module || x.type != y.type ||
            x.bind != y.bind || x.defined != y.defined || x.value != y.value || x.size != y.size) return "symbol";
    }
    if (!SameRelocs(a.relocations, b.relocations)) return "relocations";
    if (!SameRelocs(a.plt_relocations, b.plt_relocations)) return "PLT relocations";
    if (a.init != b.init || a.fini != b.fini || a.init_array != b.init_array ||
        a.init_array_size != b.init_array_size || a.fini_array != b.fini_array ||
        a.fini_array_size != b.fini_array_size || a.preinit_array != b.preinit_array ||
        a.preinit_array_size != b.preinit_array_size) return "init / fini";
    if (a.proc_param != b.proc_param || a.proc_param_size != b.proc_param_size ||
        a.module_param != b.module_param || a.module_param_size != b.module_param_size ||
        a.eh_frame_hdr != b.eh_frame_hdr || a.eh_frame_hdr_size != b.eh_frame_hdr_size || a.pltgot != b.pltgot) return "parameters";
    return nullptr;
}

void TestBareElf(const Loader::ModuleImage& from_self, const Json& want) {
    const char* file = from_self.file_name.c_str();
    Loader::ModuleImage from_elf;
    from_elf.file_name = from_self.file_name;
    from_elf.file = MakeBareElf(from_self.file, want);
    const size_t elf_size = from_elf.file.size();
    std::string error;
    if (!Check(Loader::ParseModuleImage(&from_elf, &error), "%s as bare ELF: refused: %s", file, error.c_str())) {
        return;
    }
    const char* difference = FirstDifference(from_self, from_elf);
    Check(difference == nullptr, "%s as bare ELF: differs from the SELF in: %s", file, difference ? difference : "");
    // In a bare ELF a segment's bytes are at its ELF offset.
    bool offsets_ok = true;
    for (size_t i = 0; i < from_elf.segments.size(); ++i) {
        const Json& seg = want["image"]["segments"][i];
        const Json& ph = want["program_headers"][static_cast<size_t>(seg["segment"].Num())];
        offsets_ok = offsets_ok && from_elf.segments[i].data_offset == ph["elf_offset"].Num();
    }
    Check(offsets_ok, "%s as bare ELF: segment bytes are not at their ELF offsets", file);
    std::printf("  %-16s rebuilt as bare ELF (0x%zx bytes): %s\n", file, elf_size,
                difference == nullptr && offsets_ok ? "same image as from the SELF" : "DIFFERENT");
}

// ---- 6. damaged files ---------------------------------------------------------------------------

template <typename T>
T Peek(const std::vector<u8>& bytes, u64 at) {
    T value{};
    std::memcpy(&value, bytes.data() + at, sizeof(T));
    return value;
}

template <typename T>
void Poke(std::vector<u8>& bytes, u64 at, T value) {
    std::memcpy(bytes.data() + at, &value, sizeof(T));
}

// File position of the value of a dynamic tag (first occurrence), from the census' position of
// the dynamic table.
u64 TagValueAt(const std::vector<u8>& bytes, const Json& want, u64 tag) {
    const u64 start = want["dynamic"]["file_pos"].Num();
    const u64 size = want["dynamic"]["size"].Num();
    for (u64 at = start; at + 16 <= start + size; at += 16) {
        if (Peek<u64>(bytes, at) == tag) {
            return at + 8;
        }
    }
    return 0;
}

// Position of a field of program header `index`.
u64 ProgramHeaderAt(const Json& want, u64 index, u64 field_offset) {
    return want["container"]["elf_header_at"].Num() + 0x40 + 0x38 * index + field_offset;
}

u64 HeaderIndexOfType(const Json& want, const char* type_name) {
    for (const Json& ph : want["program_headers"].items) {
        if (ph["type_name"].Str() == type_name) {
            return ph["index"].Num();
        }
    }
    return 0;
}

// Parses a damaged copy and expects a refusal whose message contains `expected`.
void ExpectRefusal(const char* what, std::vector<u8> bytes, const char* expected) {
    Loader::ModuleImage image;
    image.file_name = "damaged";
    image.file = std::move(bytes);
    std::string error;
    g_log_muted = true;
    const bool accepted = Loader::ParseModuleImage(&image, &error);
    g_log_muted = false;
    const bool ok = !accepted && error.find(expected) != std::string::npos;
    Check(ok, "damaged file (%s): %s; expected a refusal containing '%s'", what,
          accepted ? "accepted" : ("refused with: " + error).c_str(), expected);
    std::printf("  %-4s %-58s -> %s\n", ok ? "ok" : "FAIL", what, accepted ? "(accepted)" : error.c_str());
}

void TestDamagedFiles(const Loader::ModuleImage& good, const Json& want) {
    std::printf("Damaged copies of %s must be refused with a message naming the broken part\n", good.file_name.c_str());
    const std::vector<u8>& original = good.file;
    const u64 elf_at = want["container"]["elf_header_at"].Num();
    const Json& tables = want["dynamic"]["tables"];
    std::vector<u8> bytes;

    ExpectRefusal("empty file", {}, "too short");

    bytes = original;
    bytes[0] ^= 0xFF;
    ExpectRefusal("first byte changed", bytes, "neither a SELF container nor an ELF file");

    bytes.assign(original.begin(), original.begin() + 0x30);
    ExpectRefusal("cut after 0x30 bytes", bytes, "SELF entry table");

    bytes.assign(original.begin(), original.begin() + static_cast<size_t>(elf_at) + 0x20);
    ExpectRefusal("cut inside the ELF header", bytes, "truncated ELF header");

    bytes.assign(original.begin(), original.begin() + original.size() / 2);
    ExpectRefusal("cut in half", bytes, "the file is truncated");

    bytes = original;
    Poke<u64>(bytes, 0x20 + 0x20 * 1, Peek<u64>(bytes, 0x20 + 0x20 * 1) | 2);
    ExpectRefusal("SELF entry 1 marked encrypted", bytes, "is encrypted");

    bytes = original;
    Poke<u64>(bytes, 0x20 + 0x20 * 1, Peek<u64>(bytes, 0x20 + 0x20 * 1) | 8);
    ExpectRefusal("SELF entry 1 marked compressed", bytes, "is compressed");

    bytes = original;
    Poke<u64>(bytes, 0x20 + 0x20 * 1 + 0x10, Peek<u64>(bytes, 0x20 + 0x20 * 1 + 0x10) - 0x100);
    ExpectRefusal("SELF entry 1 shorter than its segment", bytes, "needs 0x");

    bytes = original;
    Poke<u8>(bytes, elf_at, 0x7E);
    ExpectRefusal("ELF magic changed", bytes, "no ELF header");

    bytes = original;
    Poke<u16>(bytes, elf_at + 0x12, 0xB7);
    ExpectRefusal("e_machine = AArch64", bytes, "not an x86-64 program");

    bytes = original;
    Poke<u16>(bytes, elf_at + 0x10, 0xFE00);
    ExpectRefusal("e_type = 0xfe00 (fixed address)", bytes, "fixed address");

    bytes = original;
    Poke<u16>(bytes, elf_at + 0x10, 2);
    ExpectRefusal("e_type = 2 (plain executable)", bytes, "not a PS4 program");

    bytes = original;
    Poke<u16>(bytes, elf_at + 0x36, 0x40);
    ExpectRefusal("e_phentsize = 0x40", bytes, "program header table");

    bytes = original;
    Poke<u64>(bytes, elf_at + 0x20, 0x7FFFFFFF);
    ExpectRefusal("e_phoff beyond the file", bytes, "program header table");

    bytes = original;
    Poke<u32>(bytes, ProgramHeaderAt(want, HeaderIndexOfType(want, "SCE_DYNLIBDATA"), 0), 0x61000099);
    ExpectRefusal("SCE_DYNLIBDATA header given another type", bytes, "SCE_DYNLIBDATA");

    bytes = original;
    Poke<u64>(bytes, ProgramHeaderAt(want, 0, 0x28), Peek<u64>(bytes, ProgramHeaderAt(want, 0, 0x20)) - 1);
    ExpectRefusal("segment 0: memory size below file size", bytes, "larger than memory size");

    bytes = original;
    Poke<u64>(bytes, ProgramHeaderAt(want, 1, 0x10), 0x4000);
    ExpectRefusal("segment 1 moved onto segment 0", bytes, "overlaps");

    bytes = original;
    {
        const u64 tls = HeaderIndexOfType(want, "PT_TLS");
        Poke<u64>(bytes, ProgramHeaderAt(want, tls, 0x20), Peek<u64>(bytes, ProgramHeaderAt(want, tls, 0x28)) + 8);
    }
    ExpectRefusal("PT_TLS: file size above memory size", bytes, "TLS template");

    bytes = original;
    Poke<u64>(bytes, ProgramHeaderAt(want, HeaderIndexOfType(want, "PT_TLS"), 0x30), 24);
    ExpectRefusal("PT_TLS: alignment 24", bytes, "TLS template");

    bytes = original;
    Poke<u64>(bytes, ProgramHeaderAt(want, HeaderIndexOfType(want, "GNU_EH_FRAME"), 0x10), 0x7FFFFFF000ull);
    ExpectRefusal("GNU_EH_FRAME outside the image", bytes, "GNU_EH_FRAME");

    bytes = original;
    Poke<u64>(bytes, elf_at + 0x18, want["image"]["segments"][size_t{1}]["vaddr"].Num() + 0x10);
    ExpectRefusal("entry point in a data segment", bytes, "entry point");

    struct TagDamage {
        const char* what;
        u64 tag;
        u64 value;
        const char* expected;
    };
    const TagDamage tag_damage[] = {
        {"DT_SCE_STRSZ far too large", Loader::kDtSceStrSize, 0x7FFFFFFF, "string table"},
        {"DT_SCE_STRTAB beyond SCE_DYNLIBDATA", Loader::kDtSceStrTab, 0x7FFFFFFF, "string table"},
        {"DT_SCE_SYMTABSZ far too large", Loader::kDtSceSymTabSize, 0x7FFFFFF8, "symbol table"},
        {"DT_SCE_SYMTABSZ not a multiple of 24", Loader::kDtSceSymTabSize, 0x31, "symbol table"},
        {"DT_SCE_SYMTAB beyond SCE_DYNLIBDATA", Loader::kDtSceSymTab, 0xFFFFFFFFFFFFFFF0ull, "symbol table"},
        {"DT_SCE_SYMENT = 16", Loader::kDtSceSymEnt, 16, "DT_SCE_SYMENT"},
        {"DT_SCE_RELASZ far too large", Loader::kDtSceRelaSize, 0x7FFFFFF8, "relocation table (DT_SCE_RELA)"},
        {"DT_SCE_RELASZ not a multiple of 24", Loader::kDtSceRelaSize, 0x19, "relocation table (DT_SCE_RELA)"},
        {"DT_SCE_RELAENT = 16", Loader::kDtSceRelaEnt, 16, "DT_SCE_RELAENT"},
        {"DT_SCE_PLTRELSZ far too large", Loader::kDtScePltRelSize, 0x7FFFFFF8, "PLT relocation table (DT_SCE_JMPREL)"},
        {"DT_SCE_JMPREL beyond SCE_DYNLIBDATA", Loader::kDtSceJmpRel, 0x7FFFFFF8, "PLT relocation table (DT_SCE_JMPREL)"},
        {"DT_SCE_PLTREL = 17 (entries without addend)", Loader::kDtScePltRel, 17, "DT_SCE_PLTREL"},
        {"DT_SCE_HASHSZ far too large", Loader::kDtSceHashSize, 0x7FFFFFF8, "hash table"},
        {"DT_SCE_HASHSZ = 8", Loader::kDtSceHashSize, 8, "hash table"},
        {"DT_INIT in a data segment", Loader::kDtInit, want["image"]["segments"][size_t{2}]["vaddr"].Num() + 8, "DT_INIT"},
        {"DT_FINI outside the image", Loader::kDtFini, 0x7FFFFFF000ull, "DT_FINI"},
        {"DT_INIT_ARRAYSZ far too large", Loader::kDtInitArraySize, 0x10000000, "DT_INIT_ARRAY"},
        {"DT_PREINIT_ARRAYSZ = 12", Loader::kDtPreinitArraySize, 12, "DT_PREINIT_ARRAY"},
        {"DT_NEEDED name outside the string table", Loader::kDtNeeded, 0x7FFFFFFF, "needed file (DT_NEEDED)"},
        {"DT_SCE_MODULE_INFO name outside the string table", Loader::kDtSceModuleInfo, 0x0101'7FFFFFFFull, "module table (DT_SCE_MODULE_INFO)"},
        {"DT_SCE_IMPORT_LIB name outside the string table", Loader::kDtSceImportLib, 0x0001'7FFFFFFFull, "library table (DT_SCE_IMPORT_LIB)"},
    };
    for (const TagDamage& damage : tag_damage) {
        bytes = original;
        const u64 at = TagValueAt(bytes, want, damage.tag);
        if (!Check(at != 0, "the test could not find tag 0x%llx in the dynamic table", static_cast<unsigned long long>(damage.tag))) {
            continue;
        }
        Poke<u64>(bytes, at, damage.value);
        ExpectRefusal(damage.what, bytes, damage.expected);
    }

    // Remove one of a table's two tags: turn DT_SCE_RELASZ into an unknown-but-harmless DT_DEBUG.
    bytes = original;
    Poke<u64>(bytes, TagValueAt(bytes, want, Loader::kDtSceRelaSize) - 8, Loader::kDtDebug);
    ExpectRefusal("DT_SCE_RELASZ removed", bytes, "but not its partner");

    const u64 symtab = tables["symtab"]["file_pos"].Num();
    const u64 rela = tables["rela"]["file_pos"].Num();
    const u64 jmprel = tables["jmprel"]["file_pos"].Num();

    bytes = original;
    Poke<u32>(bytes, symtab + 24 * 5, 0x7FFFFFF0);
    ExpectRefusal("symbol 5: name outside the string table", bytes, "symbol 5 has its name");

    bytes = original;
    Poke<u64>(bytes, rela + 24 * 3 + 8, (static_cast<u64>(0x00FFFFFF) << 32) | 1);
    ExpectRefusal("RELA entry 3 names symbol 0xffffff", bytes, "entry 3 names symbol");

    bytes = original;
    Poke<u64>(bytes, rela + 24 * 2, 0x7FFFFFF000ull);
    ExpectRefusal("RELA entry 2 writes outside the image", bytes, "outside every segment");

    bytes = original;
    Poke<u64>(bytes, rela + 24 * 2, good.image_size - 4);
    ExpectRefusal("RELA entry 2 writes across the image end", bytes, "outside every segment");

    bytes = original;
    Poke<u64>(bytes, jmprel + 24 * 1, 0xFFFFFFFFFFFFFFFCull);
    ExpectRefusal("JMPREL entry 1 writes at 0xfffffffffffffffc", bytes, "PLT relocation table (DT_SCE_JMPREL): entry 1");
}

// Random damage to the headers and the linking tables: the reader must refuse or accept without
// crashing, and whatever it accepts must stay inside the file and inside its own tables.
void TestRandomDamage(const Loader::ModuleImage& good, const Json& want, int rounds) {
    const std::vector<u8>& original = good.file;
    const u64 headers_end = want["container"]["elf_header_at"].Num() + 0x40 + 0x38 * want["elf_header"]["phnum"].Num();
    const u64 dynlib_at = want["dynamic"]["dynlibdata_file_pos"].Num();
    const u64 dynlib_size = want["dynamic"]["dynlibdata_size"].Num();
    const u64 dynamic_at = want["dynamic"]["file_pos"].Num();
    const u64 dynamic_size = want["dynamic"]["size"].Num();

    int accepted = 0, refused = 0, broken_promises = 0;
    g_log_muted = true;
    for (int round = 0; round < rounds; ++round) {
        Loader::ModuleImage image;
        image.file_name = "damaged";
        image.file = original;
        std::vector<u8>& bytes = image.file;
        const int changes = 1 + static_cast<int>(Random() % 4);
        for (int c = 0; c < changes; ++c) {
            // Where: the container and ELF headers, the dynamic table, or anywhere in the tables.
            u64 at = 0;
            switch (Random() % 4) {
            case 0: at = Random() % headers_end; break;
            case 1: at = dynamic_at + Random() % dynamic_size; break;
            default: at = dynlib_at + Random() % dynlib_size; break;
            }
            // What: one byte, or a whole 64-bit field set to an awkward value.
            if (Random() % 2 == 0 || at + 8 > bytes.size()) {
                bytes[at] = static_cast<u8>(Random());
            } else {
                static constexpr u64 kAwkward[] = {0, 1, 7, 0x17, 0x18, 0x7FFFFFFF, 0xFFFFFFFF, 0x100000000ull,
                                                   0x7FFFFFFFFFFFFFFFull, 0xFFFFFFFFFFFFFFFFull, 0xFFFFFFFFFFFFFFF8ull};
                Poke<u64>(bytes, at & ~7ull, kAwkward[Random() % std::size(kAwkward)]);
            }
        }
        if (Random() % 8 == 0) {
            bytes.resize(static_cast<size_t>(Random() % bytes.size()));
        }

        std::string error;
        if (!Loader::ParseModuleImage(&image, &error)) {
            ++refused;
            broken_promises += error.empty();
            continue;
        }
        ++accepted;
        bool sound = true;
        for (const Loader::Segment& segment : image.segments) {
            sound = sound && segment.filesz <= segment.memsz && segment.data_offset <= image.file.size() &&
                    segment.filesz <= image.file.size() - segment.data_offset &&
                    segment.vaddr + segment.memsz <= image.image_size;
        }
        for (const std::vector<Loader::Reloc>* table : {&image.relocations, &image.plt_relocations}) {
            for (const Loader::Reloc& reloc : *table) {
                sound = sound && reloc.symbol < image.symbols.size() && reloc.offset < image.image_size &&
                        image.image_size - reloc.offset >= 8;
            }
        }
        broken_promises += !sound;
    }
    g_log_muted = false;
    Check(broken_promises == 0, "random damage to %s: %d results broke the reader's promises", good.file_name.c_str(), broken_promises);
    std::printf("  %-16s %d randomly damaged copies: %d refused, %d accepted, %d unsound results, no crash\n",
                good.file_name.c_str(), rounds, refused, accepted, broken_promises);
}

} // namespace

int wmain(int argc, wchar_t** argv) {
    const std::wstring root = argc > 1 ? argv[1] : L".";
    std::setvbuf(stdout, nullptr, _IOFBF, 1 << 16);

    TestSha1();
    TestKnownNids();

    std::string census_text;
    Json census;
    if (!ReadTextFile(root + L"\\local\\analysis\\census.json", &census_text) ||
        !JsonParser(census_text).Parse(&census)) {
        std::printf("cannot read local\\analysis\\census.json below the project root; run the test from the project root\n");
        return 2;
    }
    TestCensusNids(census);

    // The three program files of the game.
    static const wchar_t* const kFiles[] = {L"eboot.bin", L"libc.prx", L"libSceFios2.prx"};
    std::vector<Loader::ModuleImage> images(std::size(kFiles));
    bool all_loaded = true;
    for (size_t i = 0; i < std::size(kFiles); ++i) {
        const Json& want = census["files"][i];
        std::string error;
        const int warnings_before = g_log_warnings;
        const bool loaded = Loader::LoadModuleImage(root + L"\\local\\game-bin\\" + kFiles[i], &images[i], &error);
        all_loaded = all_loaded && loaded;
        if (!Check(loaded, "LoadModuleImage refused a game file: %s", error.c_str())) {
            continue;
        }
        SameText("census order", "file name", images[i].file_name, want["file"].Str());
        CompareWithCensus(images[i], want);
        Check(g_log_warnings == warnings_before, "%s: the loader logged %d warnings", images[i].file_name.c_str(),
              g_log_warnings - warnings_before);
        std::printf("  loader warnings for this file: %d\n", g_log_warnings - warnings_before);
    }
    std::printf("Loader log (info and above) while loading the three files\n");
    for (const std::string& line : g_log_lines) {
        std::printf("  %s\n", line.c_str());
    }

    if (all_loaded) {
        std::printf("Hash tables of the files (key 'NID#library#module' from the loaded symbols)\n");
        for (size_t i = 0; i < images.size(); ++i) {
            TestHashTable(images[i], census["files"][i]);
        }
        std::printf("Bare ELF\n");
        for (size_t i = 0; i < images.size(); ++i) {
            TestBareElf(images[i], census["files"][i]);
        }
        TestDamagedFiles(images[2], census["files"][size_t{2}]);
        std::printf("Random damage\n");
        TestRandomDamage(images[2], census["files"][size_t{2}], 4000);
        TestRandomDamage(images[1], census["files"][size_t{1}], 1500);
    }

    // A path that does not exist.
    {
        Loader::ModuleImage image;
        std::string error;
        const bool loaded = Loader::LoadModuleImage(root + L"\\local\\game-bin\\no-such-file.prx", &image, &error);
        Check(!loaded && error.find("no-such-file.prx: cannot open the file") != std::string::npos,
              "missing file: expected a refusal naming the file, got: %s", error.c_str());
        std::printf("Missing file -> %s\n", error.c_str());
    }

    std::printf("\nTOTAL: %d checks, %d failed\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
