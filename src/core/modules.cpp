// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/modules.h"

#include <cstdio>

#include <windows.h>

namespace Modules {
namespace {

// Modules are never unloaded in this program, so a Module* stays valid for the life of the
// process. The list is given room for more modules than a game ever loads, which keeps All()
// stable while another thread adds a module (push_back never moves the elements).
constexpr size_t kReservedModules = 256;

struct Table {
    SRWLOCK lock = SRWLOCK_INIT;
    std::vector<Module*> list;
    Table() {
        list.reserve(kReservedModules);
    }
};

Table& GetTable() {
    static Table* table = new Table;
    return *table;
}

struct SharedLock {
    explicit SharedLock(SRWLOCK& l) : lock(l) {
        AcquireSRWLockShared(&lock);
    }
    ~SharedLock() {
        ReleaseSRWLockShared(&lock);
    }
    SRWLOCK& lock;
};

char Lower(char c) {
    return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
}

// "/app0/sce_module/libc.prx" -> "libc": no folders, no extension.
std::string_view Stem(std::string_view name) {
    const size_t slash = name.find_last_of("/\\");
    if (slash != std::string_view::npos) {
        name.remove_prefix(slash + 1);
    }
    const size_t dot = name.find_last_of('.');
    if (dot != std::string_view::npos && dot != 0) {
        name = name.substr(0, dot);
    }
    return name;
}

bool SameText(std::string_view a, std::string_view b) {
    if (a.size() != b.size()) {
        return false;
    }
    for (size_t i = 0; i < a.size(); ++i) {
        if (Lower(a[i]) != Lower(b[i])) {
            return false;
        }
    }
    return true;
}

} // namespace

const std::vector<Module*>& All() {
    return GetTable().list;
}

Module* Add(Module&& m) {
    Table& table = GetTable();
    Module* module = new Module(std::move(m));
    AcquireSRWLockExclusive(&table.lock);
    module->handle = static_cast<s32>(table.list.size()); // 0 = the executable, loaded first
    table.list.push_back(module);
    ReleaseSRWLockExclusive(&table.lock);
    return module;
}

Module* Main() {
    Table& table = GetTable();
    SharedLock guard{table.lock};
    return table.list.empty() ? nullptr : table.list.front();
}

Module* ByHandle(s32 handle) {
    Table& table = GetTable();
    SharedLock guard{table.lock};
    if (handle < 0 || static_cast<size_t>(handle) >= table.list.size()) {
        return nullptr;
    }
    return table.list[static_cast<size_t>(handle)];
}

Module* ByAddress(u64 addr) {
    Table& table = GetTable();
    SharedLock guard{table.lock};
    for (Module* module : table.list) {
        if (addr >= module->base && addr - module->base < module->size) {
            return module;
        }
    }
    return nullptr;
}

Module* ByName(std::string_view file_name) {
    const std::string_view wanted = Stem(file_name);
    if (wanted.empty()) {
        return nullptr;
    }
    Table& table = GetTable();
    SharedLock guard{table.lock};
    for (Module* module : table.list) {
        if (SameText(Stem(module->name), wanted)) {
            return module;
        }
    }
    return nullptr;
}

u64 FindExport(std::string_view nid) {
    const std::string key{nid};
    Table& table = GetTable();
    SharedLock guard{table.lock};
    for (const Module* module : table.list) {
        const auto it = module->exports.find(key);
        if (it != module->exports.end()) {
            return it->second;
        }
    }
    return 0;
}

std::string Describe(u64 addr) {
    char text[96];
    if (const Module* module = ByAddress(addr)) {
        std::snprintf(text, sizeof(text), "%s+0x%llx", module->name.c_str(), addr - module->base);
    } else {
        std::snprintf(text, sizeof(text), "0x%llx", addr);
    }
    return text;
}

} // namespace Modules
