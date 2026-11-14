// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <string>

#include "base/types.h"
#include "loader/byte_view.h"
#include "loader/module_image.h"

// The linking information of a PS4 program file.
//
// A PS4 file has no section headers. Everything about linking is reached from the dynamic table
// (PT_DYNAMIC), and that table and all it points to live in the SCE_DYNLIBDATA segment, which is
// read from the file and never mapped. Sony's own tags (0x610000xx) give offsets into
// SCE_DYNLIBDATA: string table, symbol table, two relocation tables, hash table. Standard tags
// (DT_INIT, DT_INIT_ARRAY, ...) hold virtual addresses of the image.
//
// Symbols are not stored by name. A symbol's "name" is "NID#L#M": the 11-character NID, the id of
// its library and the id of its module; the ids index the library and module tables that the
// dynamic table also carries.
namespace Loader {

// Reads the dynamic table `dynamic` and the tables it names inside `dynlib_data`, and fills the
// linking part of `image`: needed_files, module_info, needed_modules, import_libraries,
// export_libraries, symbols, relocations, plt_relocations, init / fini and the three function
// pointer arrays, pltgot. `image->segments` must already be filled: relocation targets are checked
// against it. Returns false with a message naming the broken table.
bool ReadLinkTables(ByteView dynamic, ByteView dynlib_data, ModuleImage* image, std::string* error);

// The classic System V ELF hash, which DT_SCE_HASH is built with. The key of a symbol is
// "NID#library name#module name" (the names, not the id characters stored in the string table).
u32 ElfHash(std::string_view key);

} // namespace Loader
