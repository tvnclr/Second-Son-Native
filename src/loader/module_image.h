// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <string>
#include <string_view>
#include <vector>

#include "base/types.h"

// What a PS4 program file (eboot.bin, *.prx) contains, read into plain structures. Parsing only:
// nothing here maps memory or runs code. The linker (core/linker.h) consumes it.
//
// The files are "SELF" containers around a 64-bit ELF with Sony's own dynamic tables; symbols are
// named by an 11-character hash (NID) plus the library and module they belong to.
namespace Loader {

// Program header types and flags used by the loader.
inline constexpr u32 kPtLoad = 1;
inline constexpr u32 kPtDynamic = 2;
inline constexpr u32 kPtTls = 7;
inline constexpr u32 kPtSceDynlibData = 0x61000000;
inline constexpr u32 kPtSceProcParam = 0x61000001;
inline constexpr u32 kPtSceModuleParam = 0x61000002;
inline constexpr u32 kPtSceRelro = 0x61000010;
inline constexpr u32 kPtGnuEhFrame = 0x6474E550;
inline constexpr u32 kPfExec = 1;
inline constexpr u32 kPfWrite = 2;
inline constexpr u32 kPfRead = 4;

// x86-64 relocation types that occur in PS4 files.
inline constexpr u32 kRel64 = 1;
inline constexpr u32 kRelGlobDat = 6;
inline constexpr u32 kRelJumpSlot = 7;
inline constexpr u32 kRelRelative = 8;
inline constexpr u32 kRelDtpMod64 = 16;
inline constexpr u32 kRelDtpOff64 = 17;
inline constexpr u32 kRelTpOff64 = 18;

// A program header that occupies memory when the module is mapped (PT_LOAD or SCE_RELRO).
struct Segment {
    u32 type = 0;
    u32 flags = 0;       // kPf* bits
    u64 vaddr = 0;       // relative to the module's base
    u64 memsz = 0;
    u64 filesz = 0;      // bytes present in the file; the rest of memsz is zero
    u64 align = 0;
    u64 data_offset = 0; // where those bytes start inside ModuleImage::file
};

struct TlsTemplate {
    bool present = false;
    u64 vaddr = 0;  // initialised bytes, inside one of the segments
    u64 filesz = 0;
    u64 memsz = 0;
    u64 align = 0;
};

// An entry of the module / library tables of the dynamic section.
struct NamedId {
    std::string name; // "libkernel", "libSceGnmDriver"
    u16 id = 0;
    u8 version_major = 0;
    u8 version_minor = 0;
};

enum class SymbolType : u8 { None, Object, Function, Tls, Other };
enum class SymbolBind : u8 { Local, Global, Weak, Other };

struct Symbol {
    std::string nid;     // 11 characters; empty for the null symbol or names without the NID form
    std::string library; // from the import / export library table; empty when the id is unknown
    std::string module;
    SymbolType type = SymbolType::None;
    SymbolBind bind = SymbolBind::Local;
    bool defined = false; // false = the module imports it
    u64 value = 0;        // vaddr when defined (offset inside the TLS block for Tls symbols)
    u64 size = 0;
};

struct Reloc {
    u64 offset = 0; // vaddr of the 8 bytes to patch
    u32 type = 0;   // kRel*
    u32 symbol = 0; // index into ModuleImage::symbols (0 = none)
    s64 addend = 0;
};

struct ModuleImage {
    std::wstring path;
    std::string file_name;   // "eboot.bin"
    bool is_library = false; // a .prx (ELF type 0xFE18) rather than the executable (0xFE10)
    u64 entry = 0;           // e_entry vaddr, 0 when the file has none
    u64 image_size = 0;      // highest vaddr + memsz over the segments, rounded up to 0x4000

    std::vector<Segment> segments;
    TlsTemplate tls;

    std::vector<std::string> needed_files; // DT_NEEDED: "libkernel.sprx", "libc.prx", ...
    NamedId module_info;
    std::vector<NamedId> needed_modules;
    std::vector<NamedId> import_libraries;
    std::vector<NamedId> export_libraries;

    std::vector<Symbol> symbols;         // whole dynamic symbol table; index = ELF symbol index
    std::vector<Reloc> relocations;      // SCE_RELA table
    std::vector<Reloc> plt_relocations;  // SCE_JMPREL table

    u64 init = 0; // DT_INIT vaddr; for a library this is its start routine
    u64 fini = 0;
    // Whether the file has the entry at all: the game's libraries have DT_INIT = 0, meaning
    // "the start routine is the first function of the image", not "none".
    bool has_init = false;
    bool has_fini = false;
    u64 init_array = 0, init_array_size = 0;       // vaddr and size in bytes
    u64 fini_array = 0, fini_array_size = 0;
    u64 preinit_array = 0, preinit_array_size = 0;

    u64 proc_param = 0, proc_param_size = 0;       // SCE_PROCPARAM segment (executable)
    u64 module_param = 0, module_param_size = 0;   // SCE_MODULEPARAM segment (libraries)
    u64 eh_frame_hdr = 0, eh_frame_hdr_size = 0;   // GNU_EH_FRAME segment
    u64 pltgot = 0;

    std::vector<u8> file; // the file's bytes; Segment::data_offset points into it
};

// Reads a SELF container or a bare ELF64. Returns false and fills `error` when the file cannot be
// used (not a PS4 program, encrypted or compressed segments, truncated tables).
bool LoadModuleImage(const std::wstring& path, ModuleImage* out, std::string* error);

// The NID of a symbol name ("sceKernelUsleep" -> "1jfXLRVzisc").
std::string ComputeNid(std::string_view name);

} // namespace Loader
