// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "base/types.h"
#include "loader/module_image.h"

// The game's program files once they are mapped: the executable and the libraries it ships.
// Filled by the linker; read by the kernel layer (module queries, symbol lookup) and by the crash
// reporter to turn addresses into "file+offset".
namespace Modules {

struct Module {
    std::string name; // file name: "eboot.bin", "libc.prx"
    s32 handle = 0;   // 0 = the executable; libraries count up from 1
    u64 base = 0;     // where vaddr 0 of the file is mapped
    u64 size = 0;
    u64 entry = 0;    // absolute addresses; 0 = none
    u64 init = 0;
    u64 fini = 0;
    u32 tls_index = 0; // 0 = the module has no thread-local data
    u64 proc_param = 0, proc_param_size = 0;
    u64 eh_frame_hdr = 0, eh_frame_hdr_size = 0;
    bool started = false; // its start routine has run
    Loader::ModuleImage image;
    std::unordered_map<std::string, u64> exports; // NID -> absolute address
};

const std::vector<Module*>& All(); // load order; element 0 is the executable
Module* Add(Module&& m);           // linker only
Module* Main();
Module* ByHandle(s32 handle);
Module* ByAddress(u64 addr);
Module* ByName(std::string_view file_name); // case-insensitive, with or without extension

u64 FindExport(std::string_view nid); // first module that exports it; 0 when none
std::string Describe(u64 addr);       // "eboot.bin+0x1eff00", or the bare address when unknown

} // namespace Modules
