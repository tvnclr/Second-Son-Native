// SPDX-License-Identifier: GPL-3.0-or-later
#include "gpu/shader_packs.h"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <filesystem>
#include <map>
#include <mutex>
#include <thread>
#include <unordered_set>

#include <windows.h>

namespace Gpu::ShaderPacks {
namespace {

u32 Word(const u8* data, u64 at) {
    u32 value;
    std::memcpy(&value, data + at, 4);
    return value;
}

u64 Pointer(const u8* data, u64 at) {
    u64 value;
    std::memcpy(&value, data + at, sizeof(value));
    return value;
}

struct Block { // a program's code in the file
    u64 offset;
    u32 bytes; // with the description
    u32 hash;
    u32 kind = 4;
};

struct Header {
    u32 stored; // word 2: the order of the headers
    u32 bytes;
    u32 resources1, resources2, threads[3];
};

u64 DescriptionOf(const Block& block) { return block.offset + block.bytes - 28; }

// Locate the description from a material's graphics header. Its low 23 bits give the size
// including OrbShdr, also in packs whose graphics code begins directly with its first instruction.
Block MaterialBlock(const u8* data, u64 payload, u64 payload_bytes, u64 header, u32 kind) {
    if (header == 0 || header >= payload_bytes || payload_bytes - header < 16) {
        return {};
    }
    const u64 code = Pointer(data, payload + header + 8);
    const u32 bytes = Word(data, payload + header) & 0x7FFFFF;
    if (code >= payload_bytes || bytes < 36 || bytes > payload_bytes - code || ((code | bytes) & 3) != 0) {
        return {};
    }
    const u64 description = payload + code + bytes - 28;
    if (std::memcmp(data + description, "OrbShdr", 7) != 0 || ((Word(data, description + 8) >> 2) & 0xF) != kind) {
        return {};
    }
    return {payload + code, bytes, Word(data, description + 16), kind};
}

// For the remaining descriptions, locate the corresponding prologue "s_mov_b32 vcc_hi,
// literal" (0xBEEB03FF, literal). The description follows the start by (literal + 1) * 8.
void FindBlocks(const u8* data, u64 size, std::vector<Block>* blocks, std::vector<Block>* others,
                std::vector<std::pair<u64, u32>>* unresolved) {
    static const u8 kMark[7] = {'O', 'r', 'b', 'S', 'h', 'd', 'r'};
    const u8* at = data;
    const u8* const end = data + size;
    const size_t material_blocks = others != nullptr ? others->size() : 0;
    while (end - at >= 28) {
        at = static_cast<const u8*>(std::memchr(at, 'O', static_cast<size_t>(end - at - 27)));
        if (at == nullptr) {
            break;
        }
        const u64 description = static_cast<u64>(at - data);
        ++at;
        if (std::memcmp(data + description, kMark, sizeof(kMark)) != 0) {
            continue;
        }
        const u32 kind = (Word(data, description + 8) >> 2) & 0xF;
        std::vector<Block>* const output = kind == 4 ? blocks : others;
        if (output == nullptr) {
            continue;
        }
        if (unresolved != nullptr && kind < 2) {
            const auto material_end = others->begin() + material_blocks;
            const auto match = std::lower_bound(others->begin(), material_end, description,
                                                [](const Block& block, u64 at) { return DescriptionOf(block) < at; });
            if (match != material_end && DescriptionOf(*match) == description) {
                continue;
            }
        }
        const u64 lowest = description > (1u << 20) ? description - (1u << 20) : 0;
        bool found = false;
        for (u64 code = description >= 8 ? description - 8 : 0; code >= lowest && code + 8 <= description; code -= 4) {
            if (Word(data, code) == 0xBEEB03FFu && (static_cast<u64>(Word(data, code + 4)) + 1) * 8 == description - code) {
                output->push_back({code, static_cast<u32>(description + 28 - code), Word(data, description + 16), kind});
                found = true;
                break;
            }
            if (code < 4) {
                break;
            }
        }
        if (!found && unresolved != nullptr) {
            unresolved->emplace_back(description, kind);
        }
    }
}

// The headers: nine words that look like one and whose size is the size of some block. When
// auditing, a header can also resolve a description with no prologue. Some early packs put
// the payload-relative program offset in word 2: require it to lead to that exact description.
void FindHeaders(const u8* data, u64 size, const std::unordered_set<u32>& sizes, std::vector<Header>* headers,
                 std::vector<Block>* blocks, std::vector<std::pair<u64, u32>>* unresolved) {
    const bool kcap = unresolved != nullptr && !unresolved->empty() && size >= 0x98 &&
                      std::memcmp(data, "KCAP", 4) == 0 && (Word(data, 4) & 0xFFFF) == 13;
    const u64 payload = kcap ? Word(data, 0x28) : 0;
    const u64 payload_bytes = kcap ? Word(data, 0x2C) : 0;
    for (u64 at = 0; at + 36 <= size; at += 4) {
        const u32 x = Word(data, at + 24);
        if (x - 1 >= 1024 || Word(data, at + 12) != 0) {
            continue; // nearly everything ends here
        }
        const u32 y = Word(data, at + 28), z = Word(data, at + 32);
        const u32 bytes = Word(data, at) & 0x7FFFFF;
        // The words have to be ones a program can have: word 2 not empty (the packs made last hold
        // a stale address there, the others a small number; either way it gives the order), at
        // least one usage slot (a program with no buffer does nothing), no bit set above RSRC1's
        // fields (bits 0..25) nor in RSRC2's top byte (exception enables, never used by a game's
        // program). The few other places of a pack where nine words pass the tests above fail
        // these (ten of them in the main pack, all with no usage slot).
        const u32 stored = Word(data, at + 8), resources1 = Word(data, at + 16), resources2 = Word(data, at + 20);
        const u32 slots = Word(data, at) >> 24;
        if (y - 1 >= 1024 || z - 1 >= 1024 || x * y * z > 4096 || stored == 0 || slots - 1 >= 64 || resources1 == 0 ||
            (resources1 >> 26) != 0 || (resources2 >> 24) != 0) {
            continue;
        }
        bool linked = false;
        if (kcap && payload + payload_bytes <= size && stored < payload_bytes &&
            bytes >= 36 && bytes <= payload_bytes - stored && ((stored | bytes) & 3) == 0) {
            const u64 code = payload + stored;
            const u64 description = code + bytes - 28;
            const auto match = std::find(unresolved->begin(), unresolved->end(), std::make_pair(description, 4u));
            if (match != unresolved->end()) {
                blocks->push_back({code, bytes, Word(data, description + 16), 4});
                unresolved->erase(match);
                linked = true;
            }
        }
        if (linked || sizes.count(bytes) != 0) {
            headers->push_back({stored, bytes, resources1, resources2, {x, y, z}});
        }
    }
}

// KCAP v13 stores page and entry arrays in the table. Material entries (type 0x0B) contain
// their pass array; a pass links to its fetch program by a payload-relative GPU page offset.
struct GraphicsBinding {
    u64 vertex, pixel;
    FetchRoutine fetch;
    u32 input_layout, export_formats, targets;
};

void FindMaterialPrograms(const u8* data, u64 size, std::vector<FetchRoutine>* routines,
                          std::vector<GraphicsBinding>* bindings, std::vector<Block>* graphics) {
    constexpr u64 kTableHeader = 0x30, kPageBytes = 40, kEntryBytes = 12;
    constexpr u64 kMaterialHeader = 0xA0, kPassBytes = 0xB8;
    if (size < 0x98 || std::memcmp(data, "KCAP", 4) != 0 || (Word(data, 4) & 0xFFFF) != 13) {
        return;
    }
    const u64 table = Word(data, 0x18), table_bytes = Word(data, 0x1C);
    const u64 payload = Word(data, 0x28), payload_bytes = Word(data, 0x2C);
    if (table < 0x98 || table_bytes < kTableHeader || table + table_bytes > payload ||
        payload + payload_bytes > size) {
        return;
    }
    const u64 pages = Word(data, table + 8), entries = Word(data, table + 0x18);
    const u64 page_table = table + kTableHeader, entry_table = page_table + kPageBytes * pages;
    if (entry_table + kEntryBytes * entries > table + table_bytes) {
        return;
    }
    std::map<u64, u64> gpu_pages; // payload-relative start to exclusive end
    for (u64 i = 0; i < pages; ++i) {
        const u64 page = page_table + i * kPageBytes;
        const u64 bytes = Word(data, page + 4), start = Word(data, page + 8);
        if (data[page + 2] == 1 && start + bytes <= payload_bytes) {
            gpu_pages.emplace(start, start + bytes);
        }
    }
    std::unordered_set<u64> seen;
    std::unordered_set<u64> seen_graphics;
    std::map<u64, FetchRoutine> fetch_cache;
    const auto fetch_at = [&](u64 fetch) -> FetchRoutine {
        if (fetch == 0 || (fetch & 3) != 0) {
            return {};
        }
        auto gpu = gpu_pages.upper_bound(fetch);
        if (gpu == gpu_pages.begin() || fetch >= (--gpu)->second) {
            return {};
        }
        const u64 length = std::min<u64>((gpu->second - fetch) / 4, 1024);
        for (u32 n = 0; n < length; ++n) {
            if ((Word(data, payload + fetch + 4ull * n) & 0xFF80FF00u) == 0xBE802000u) {
                return {data + payload + fetch, n + 1};
            }
        }
        return {};
    };
    for (u64 i = 0; i < pages; ++i) {
        const u64 page = page_table + i * kPageBytes;
        const u64 first = Pointer(data, page + 24), count = Word(data, page + 32);
        const u64 start = Word(data, page + 8), end = start + Word(data, page + 4);
        if (first > entries || count > entries - first || end > payload_bytes) {
            continue;
        }
        for (u64 j = first; j < first + count; ++j) {
            const u64 entry = entry_table + j * kEntryBytes;
            const u64 bytes = Word(data, entry), material = Word(data, entry + 4);
            if (data[entry + 10] != 0x0B || bytes < kMaterialHeader || material < start ||
                material + bytes > end) {
                continue;
            }
            const u64 passes = Pointer(data, payload + material + 0x90);
            const u64 pass_count = Word(data, payload + material + 0x98);
            if (passes < material || passes > material + bytes || pass_count > (material + bytes - passes) / kPassBytes) {
                continue;
            }
            for (u64 k = 0; k < pass_count; ++k) {
                const u64 pass = payload + passes + k * kPassBytes;
                const u64 fetch = Pointer(data, pass + 0x30);
                const bool first = seen.insert(fetch).second;
                FetchRoutine routine;
                if (first) {
                    routine = fetch_at(fetch);
                    if (routines != nullptr && routine.words != 0) {
                        routines->push_back(routine);
                    }
                }
                if (bindings != nullptr) {
                    if (first) {
                        fetch_cache.emplace(fetch, routine);
                    } else {
                        routine = fetch_cache.at(fetch);
                    }
                    const u64 vs = Pointer(data, pass + 0x38);
                    const u64 ps = Pointer(data, pass + 0x40);
                    const Block vertex = MaterialBlock(data, payload, payload_bytes, vs, 1);
                    const Block pixel = MaterialBlock(data, payload, payload_bytes, ps, 0);
                    for (const Block& block : {vertex, pixel}) {
                        if (block.bytes != 0 && seen_graphics.insert(DescriptionOf(block)).second) {
                            graphics->push_back(block);
                        }
                    }
                    GraphicsBinding binding{};
                    if (vertex.bytes != 0) {
                        binding.vertex = vertex.offset;
                        binding.fetch = routine;
                    }
                    if (pixel.bytes != 0 && payload_bytes - ps >= 0x38) {
                        const u64 header = payload + ps;
                        binding.pixel = pixel.offset;
                        binding.input_layout = Word(data, header + 0x24);
                        binding.export_formats = Word(data, header + 0x1C);
                        const u32 mask = Word(data, header + 0x34);
                        for (u32 target = 0; target < 8; ++target) {
                            if ((mask & (0xFu << (4 * target))) != 0) {
                                binding.targets |= 1u << target;
                            }
                        }
                    }
                    bindings->push_back(binding);
                }
            }
        }
    }
}

struct Mapped {
    HANDLE file = INVALID_HANDLE_VALUE, mapping = nullptr;
    const u8* data = nullptr;
    u64 size = 0;
    ~Mapped() {
        if (data != nullptr) {
            UnmapViewOfFile(data);
        }
        if (mapping != nullptr) {
            CloseHandle(mapping);
        }
        if (file != INVALID_HANDLE_VALUE) {
            CloseHandle(file);
        }
    }
};

bool Map(const std::wstring& path, Mapped* out) {
    out->file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                            FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    LARGE_INTEGER size{};
    if (out->file == INVALID_HANDLE_VALUE || !GetFileSizeEx(out->file, &size) || size.QuadPart < 64) {
        return false;
    }
    out->mapping = CreateFileMappingW(out->file, nullptr, PAGE_READONLY, 0, 0, nullptr);
    if (out->mapping == nullptr) {
        return false;
    }
    out->data = static_cast<const u8*>(MapViewOfFile(out->mapping, FILE_MAP_READ, 0, 0, 0));
    out->size = static_cast<u64>(size.QuadPart);
    return out->data != nullptr;
}

} // namespace

Totals Scan(const std::wstring& game_folder, const std::wstring& update_folder,
            const std::function<void(const ComputeProgram&)>& found, const std::function<void(u32, u32)>& progress,
            const std::function<void(const OtherProgram&)>& other,
            const std::function<void(const FetchRoutine&)>& fetch, const PackAudit* audit) {
    LARGE_INTEGER frequency, start, done;
    QueryPerformanceFrequency(&frequency);
    QueryPerformanceCounter(&start);
    // The packs, by their path inside the game: the update's files take the place of the game's.
    std::map<std::wstring, std::wstring> packs;
    for (const std::wstring& folder : {game_folder, update_folder}) {
        std::error_code error;
        if (folder.empty() || !std::filesystem::is_directory(folder, error)) {
            continue;
        }
        for (auto it = std::filesystem::recursive_directory_iterator(
                 folder, std::filesystem::directory_options::skip_permission_denied, error);
             !error && it != std::filesystem::recursive_directory_iterator(); it.increment(error)) {
            if (it->is_regular_file(error) && it->path().extension() == L".xpps") {
                packs[std::filesystem::relative(it->path(), folder, error).wstring()] = it->path().wstring();
            }
        }
    }
    std::vector<std::wstring> paths;
    for (const auto& [name, path] : packs) {
        paths.push_back(path);
    }
    Totals totals;
    totals.files = static_cast<u32>(paths.size());
    std::mutex lock; // totals, and one call of `found` at a time
    std::atomic<u32> next{0}, finished{0};
    const auto work = [&] {
        std::vector<Block> blocks, others, graphics;
        std::vector<Header> headers;
        std::vector<FetchRoutine> routines;
        std::vector<GraphicsBinding> bindings;
        std::vector<std::pair<u64, u32>> unresolved;
        std::unordered_set<u32> sizes;
        for (u32 n = next.fetch_add(1); n < paths.size(); n = next.fetch_add(1)) {
            Mapped pack;
            blocks.clear();
            others.clear();
            graphics.clear();
            headers.clear();
            routines.clear();
            bindings.clear();
            unresolved.clear();
            sizes.clear();
            bool refused = false;
            if (Map(paths[n], &pack)) {
                if (fetch || audit != nullptr) {
                    FindMaterialPrograms(pack.data, pack.size, fetch ? &routines : nullptr,
                                         audit != nullptr ? &bindings : nullptr, &graphics);
                }
                if (found || other || audit != nullptr) {
                    std::sort(graphics.begin(), graphics.end(), [](const Block& a, const Block& b) {
                        return DescriptionOf(a) < DescriptionOf(b);
                    });
                    others.swap(graphics);
                    FindBlocks(pack.data, pack.size, found || audit != nullptr ? &blocks : nullptr,
                               other || audit != nullptr ? &others : nullptr,
                               audit != nullptr ? &unresolved : nullptr);
                }
                const bool missing_compute = audit != nullptr &&
                    std::any_of(unresolved.begin(), unresolved.end(), [](const auto& entry) { return entry.second == 4; });
                if ((found || audit != nullptr) && (!blocks.empty() || missing_compute)) {
                    for (const Block& block : blocks) {
                        sizes.insert(block.bytes);
                    }
                    FindHeaders(pack.data, pack.size, sizes, &headers, &blocks, audit != nullptr ? &unresolved : nullptr);
                    std::sort(blocks.begin(), blocks.end(),
                              [](const Block& a, const Block& b) { return a.offset < b.offset; });
                    std::stable_sort(headers.begin(), headers.end(),
                                     [](const Header& a, const Header& b) { return a.stored < b.stored; });
                    refused = headers.size() != blocks.size();
                    for (size_t i = 0; !refused && i < blocks.size(); ++i) {
                        refused = headers[i].bytes != blocks[i].bytes;
                    }
                }
            }
            std::lock_guard<std::mutex> guard(lock);
            totals.bytes += pack.size;
            for (const Block& block : others) {
                const OtherProgram program{pack.data + block.offset, block.bytes, block.kind, block.hash};
                if (other) {
                    other(program);
                }
                if (audit != nullptr && audit->block) {
                    audit->block(paths[n], block.offset, program);
                }
            }
            for (const FetchRoutine& routine : routines) {
                fetch(routine);
            }
            if (audit != nullptr) {
                if (pack.data == nullptr && audit->unreadable) {
                    audit->unreadable(paths[n]);
                }
                if (audit->unresolved_description) {
                    for (const auto& [offset, kind] : unresolved) {
                        audit->unresolved_description(paths[n], offset, kind);
                    }
                }
                for (const GraphicsBinding& binding : bindings) {
                    if (binding.vertex != 0 && audit->vertex_binding) {
                        audit->vertex_binding(paths[n], binding.vertex, binding.fetch);
                    }
                    if (binding.pixel != 0 && audit->pixel_binding) {
                        audit->pixel_binding(paths[n], binding.pixel, binding.input_layout, binding.export_formats,
                                             binding.targets);
                    }
                }
            }
            if ((found || audit != nullptr) && !blocks.empty()) {
                ++totals.with_programs;
                if (refused) {
                    ++totals.refused;
                    if (audit != nullptr && audit->block) {
                        for (const Block& block : blocks) {
                            audit->block(paths[n], block.offset,
                                         {pack.data + block.offset, block.bytes, block.kind, block.hash});
                        }
                    }
                    if (totals.refused_names.size() < 8) {
                        totals.refused_names.push_back(paths[n] + L" (" + std::to_wstring(blocks.size()) + L" programs, " +
                                                       std::to_wstring(headers.size()) + L" headers)");
                    }
                } else {
                    for (size_t i = 0; i < blocks.size(); ++i) {
                        ComputeProgram program;
                        program.code = pack.data + blocks[i].offset;
                        program.bytes = blocks[i].bytes;
                        program.resources1 = headers[i].resources1;
                        program.resources2 = headers[i].resources2;
                        std::memcpy(program.threads, headers[i].threads, sizeof(program.threads));
                        program.hash = blocks[i].hash;
                        if (found) {
                            found(program);
                        }
                        if (audit != nullptr && audit->compute) {
                            audit->compute(paths[n], blocks[i].offset, program);
                        }
                        ++totals.programs;
                    }
                }
            }
            finished.fetch_add(1);
        }
    };
    std::vector<std::thread> threads;
    const u32 count = std::clamp<u32>(std::thread::hardware_concurrency() / 2, 1, 6);
    for (u32 i = 0; i < count; ++i) {
        threads.emplace_back(work);
    }
    while (finished.load() < paths.size()) {
        Sleep(100);
        if (progress) {
            progress(finished.load(), static_cast<u32>(paths.size()));
        }
    }
    for (std::thread& thread : threads) {
        thread.join();
    }
    QueryPerformanceCounter(&done);
    totals.milliseconds = static_cast<double>(done.QuadPart - start.QuadPart) * 1000.0 /
                          static_cast<double>(frequency.QuadPart);
    return totals;
}

} // namespace Gpu::ShaderPacks
