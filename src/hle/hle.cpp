// SPDX-License-Identifier: GPL-3.0-or-later
#include "hle/hle.h"

#include <cstdio>
#include <cstring>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "base/log.h"
#include "loader/module_image.h"

namespace Hle {
namespace {

// Lets the maps keyed by std::string be searched with a std::string_view without a copy.
struct TextHash {
    using is_transparent = void;
    size_t operator()(std::string_view text) const noexcept {
        return std::hash<std::string_view>{}(text);
    }
};

struct Entry {
    Export exp;
    std::string nid;
};

struct Registry {
    std::vector<Export> pending; // registered, NID not computed yet
    std::vector<Entry> entries;  // finalized, in registration order
    // NID -> indices into `entries`: one per library that exports the NID.
    std::unordered_map<std::string, std::vector<u32>, TextHash, std::equal_to<>> by_nid;
    bool finalized = false;

    // The optional dictionary: the file's text is kept and the map points into it.
    std::string names_text;
    std::unordered_map<std::string_view, std::string_view> names;
};

// Registrations arrive from static initialisers of other source files, in an order nobody
// controls, so the storage is built the first time it is touched (and never destroyed).
Registry& GetRegistry() {
    static Registry* registry = new Registry;
    return *registry;
}

void Insert(Registry& registry, const Export& e) {
    if (e.library == nullptr || e.name == nullptr || e.address == nullptr) {
        LOG_ERROR("hle", "ignored a registration with a null library, name or address (%s:%s)",
                  e.library != nullptr ? e.library : "?", e.name != nullptr ? e.name : "?");
        return;
    }
    // A few PS4 functions have no known name: those are registered as "nid:<the 11 characters>".
    std::string nid = std::strncmp(e.name, "nid:", 4) == 0 ? std::string(e.name + 4)
                                                           : Loader::ComputeNid(e.name);
    std::vector<u32>& slots = registry.by_nid[nid];
    for (const u32 index : slots) {
        const Export& other = registry.entries[index].exp;
        if (std::strcmp(other.library, e.library) != 0) {
            continue;
        }
        if (std::strcmp(other.name, e.name) != 0) {
            LOG_ERROR("hle", "NID %s of %s is claimed by two names: %s and %s (first one kept)",
                      nid.c_str(), e.library, other.name, e.name);
        } else if (other.address != e.address) {
            LOG_WARN("hle", "%s:%s is registered twice with different addresses (first one kept)",
                     e.library, e.name);
        }
        return;
    }
    slots.push_back(static_cast<u32>(registry.entries.size()));
    registry.entries.push_back(Entry{e, std::move(nid)});
}

} // namespace

void Register(const Export& e) {
    Registry& registry = GetRegistry();
    if (registry.finalized) {
        // Late registration (nothing does it today): usable at once, but imports that were
        // already bound to a stub stay bound to it.
        Insert(registry, e);
        return;
    }
    registry.pending.push_back(e);
}

void Finalize() {
    Registry& registry = GetRegistry();
    for (const Export& e : registry.pending) {
        Insert(registry, e);
    }
    registry.pending.clear();
    registry.pending.shrink_to_fit();
    if (registry.finalized) {
        return;
    }
    registry.finalized = true;

    std::unordered_set<std::string_view> libraries;
    u32 functions = 0;
    u32 objects = 0;
    for (const Entry& entry : registry.entries) {
        libraries.insert(entry.exp.library);
        (entry.exp.is_data ? objects : functions) += 1;
    }
    LOG_INFO("hle", "%u functions and %u objects registered in %zu libraries", functions, objects,
             libraries.size());
}

void* Find(std::string_view library, std::string_view nid) {
    const Registry& registry = GetRegistry();
    const auto it = registry.by_nid.find(nid);
    if (it == registry.by_nid.end() || it->second.empty()) {
        return nullptr;
    }
    for (const u32 index : it->second) {
        if (library == registry.entries[index].exp.library) {
            return registry.entries[index].exp.address;
        }
    }
    // Same NID under another library name (the POSIX names exist in libkernel and libScePosix).
    const Export& other = registry.entries[it->second.front()].exp;
    LOG_DEBUG("hle", "%.*s:%s is provided by the registration under %s",
              static_cast<int>(library.size()), library.data(), other.name, other.library);
    return other.address;
}

std::string_view NameOf(std::string_view nid) {
    const Registry& registry = GetRegistry();
    const auto it = registry.by_nid.find(nid);
    if (it != registry.by_nid.end() && !it->second.empty()) {
        return registry.entries[it->second.front()].exp.name;
    }
    const auto name = registry.names.find(nid);
    if (name != registry.names.end()) {
        return name->second;
    }
    return {};
}

bool LoadNames(const wchar_t* tsv_path) {
    if (tsv_path == nullptr || tsv_path[0] == L'\0') {
        return false;
    }
    FILE* file = _wfopen(tsv_path, L"rb");
    if (file == nullptr) {
        return false;
    }
    std::string text;
    char chunk[64 * 1024];
    size_t got;
    while ((got = std::fread(chunk, 1, sizeof(chunk), file)) > 0) {
        text.append(chunk, got);
    }
    std::fclose(file);

    Registry& registry = GetRegistry();
    registry.names.clear();
    registry.names_text = std::move(text);
    const std::string_view all = registry.names_text;
    size_t position = 0;
    u32 bad_lines = 0;
    while (position < all.size()) {
        size_t end = all.find('\n', position);
        if (end == std::string_view::npos) {
            end = all.size();
        }
        std::string_view line = all.substr(position, end - position);
        position = end + 1;
        if (!line.empty() && line.back() == '\r') {
            line.remove_suffix(1);
        }
        if (line.empty() || line.front() == '#') {
            continue;
        }
        const size_t tab = line.find('\t');
        if (tab != 11 || tab + 1 >= line.size()) { // a NID is always 11 characters
            ++bad_lines;
            continue;
        }
        registry.names.emplace(line.substr(0, tab), line.substr(tab + 1));
    }
    if (bad_lines != 0) {
        LOG_WARN("hle", "names dictionary: %u lines are not \"NID<TAB>name\" and were skipped",
                 bad_lines);
    }
    LOG_INFO("hle", "names dictionary: %zu names", registry.names.size());
    return true;
}

u32 Count() {
    const Registry& registry = GetRegistry();
    return static_cast<u32>(registry.entries.size() + registry.pending.size());
}

} // namespace Hle
