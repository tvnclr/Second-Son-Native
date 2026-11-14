// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <string_view>

#include "base/types.h"

// Registry of the PS4 system functions (and data objects) this program provides to the game.
//
// A source file implements a function with the PS4 calling convention and registers it under the
// library and the symbol name the PS4 knows it by:
//
//     static PS4_ABI s32 sceKernelUsleep(u32 microseconds) { ... }
//     HLE_FUNCTION("libkernel", "sceKernelUsleep", sceKernelUsleep);
//
// The registry computes each symbol's NID (the 11-character hash the game's import tables use)
// from the name; the linker binds the game's imports to the registered addresses.
namespace Hle {

struct Export {
    const char* library; // as the import tables spell it: "libkernel", "libSceGnmDriver", ...
    const char* name;    // "sceKernelUsleep"
    void* address;
    bool is_data;        // a variable the game reads or writes, not a function
};

void Register(const Export& e); // from static initialisers, before main()
void Finalize();                // computes the NIDs and reports duplicates; once, before linking

// Address registered for a NID, or null. The same NID can exist in more than one PS4 library (the
// POSIX names are exported by libkernel and by libScePosix): an exact library match wins,
// otherwise any library that has the NID is used.
void* Find(std::string_view library, std::string_view nid);

// Name for a NID: registered exports first, then the optional names dictionary. Empty when unknown.
std::string_view NameOf(std::string_view nid);
// "NID<TAB>name" lines; a development aid so logs can name functions nobody implemented yet.
bool LoadNames(const wchar_t* tsv_path);
u32 Count();

struct Registrar {
    Registrar(const char* library, const char* name, void* address, bool is_data = false) {
        Register(Export{library, name, address, is_data});
    }
};

} // namespace Hle

#define HLE_CONCAT2(a, b) a##b
#define HLE_CONCAT(a, b) HLE_CONCAT2(a, b)
#define HLE_FUNCTION(library, symbol, function)                                                    \
    static const ::Hle::Registrar HLE_CONCAT(hle_registrar_, __COUNTER__) {                        \
        library, symbol, reinterpret_cast<void*>(&function)                                        \
    }
#define HLE_DATA(library, symbol, object)                                                          \
    static const ::Hle::Registrar HLE_CONCAT(hle_registrar_, __COUNTER__) {                        \
        library, symbol, static_cast<void*>(&object), true                                         \
    }
