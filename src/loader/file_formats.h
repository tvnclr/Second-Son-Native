// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <cstddef>

#include "base/types.h"
#include "loader/module_image.h"

// On-disk layouts of a PS4 program file, exactly as the bytes lie in the file (little-endian).
// These are facts of the formats (the ELF64 specification and Sony's SELF container), written
// down here once; the readers copy the records out with ByteView::Read.
//
// SELF container, as found in the game's files (decrypted dumps):
//
//     0x00  SelfHeader
//     0x20  SelfEntry x entry_count
//     then  the ELF64 header and its program headers, unchanged
//     ...   signature and digest areas we do not read
//     then  the bytes of the segments, back to back, NOT at their ELF offsets
//
// An entry with the "blocks" bit carries the bytes of the program header named by its id; an
// entry without it is a table of block digests for another entry.
namespace Loader {

// ---- SELF ------------------------------------------------------------------------------------

inline constexpr u8 kSelfMagic[4] = {0x4F, 0x15, 0x3D, 0x1D};

struct SelfHeader {
    u8 magic[4];
    u8 version;
    u8 mode;
    u8 endian;
    u8 attributes;
    u32 category;    // meaning not needed here; kept as found
    u16 header_size; // the header area: entries, ELF headers and Sony's information blocks
    u16 meta_size;   // size of the signature area that follows
    u64 file_size;   // up to the end of the last entry; a few bytes may follow it
    u16 entry_count;
    u16 flags;
    u32 reserved;
};
static_assert(sizeof(SelfHeader) == 0x20);
static_assert(offsetof(SelfHeader, header_size) == 0x0C);
static_assert(offsetof(SelfHeader, file_size) == 0x10);
static_assert(offsetof(SelfHeader, entry_count) == 0x18);

struct SelfEntry {
    u64 properties;
    u64 offset;      // of the entry's bytes in the file
    u64 file_size;   // bytes stored
    u64 memory_size; // bytes after decryption / decompression
};
static_assert(sizeof(SelfEntry) == 0x20);

// Bits of SelfEntry::properties.
inline constexpr u64 kSelfEntryEncrypted = 1ull << 1;
inline constexpr u64 kSelfEntryCompressed = 1ull << 3;
inline constexpr u64 kSelfEntryHasBlocks = 1ull << 11;
// Bits 20..31: index of the program header (entries with blocks) or of the entry a digest table
// describes (entries without).
constexpr u32 SelfEntryId(u64 properties) {
    return static_cast<u32>((properties >> 20) & 0xFFF);
}


// ---- ELF64 -----------------------------------------------------------------------------------

inline constexpr u8 kElfMagic[4] = {0x7F, 'E', 'L', 'F'};
inline constexpr u64 kElfHeaderSize = 0x40;
inline constexpr u8 kElfClass64 = 2;       // e_ident[4]
inline constexpr u8 kElfDataLittle = 1;    // e_ident[5]
inline constexpr u16 kElfMachineX64 = 0x3E;

// e_type values Sony uses.
inline constexpr u16 kEtSceExec = 0xFE00;    // executable linked at a fixed address
inline constexpr u16 kEtSceDynExec = 0xFE10; // position-independent executable (eboot.bin)
inline constexpr u16 kEtSceDynamic = 0xFE18; // library (*.prx, *.sprx)

struct ElfHeader {
    u8 ident[16];
    u16 type;
    u16 machine;
    u32 version;
    u64 entry;
    u64 phoff; // program header table, relative to the ELF header
    u64 shoff;
    u32 flags;
    u16 ehsize;
    u16 phentsize;
    u16 phnum;
    u16 shentsize;
    u16 shnum;
    u16 shstrndx;
};
static_assert(sizeof(ElfHeader) == kElfHeaderSize);
static_assert(offsetof(ElfHeader, entry) == 0x18);
static_assert(offsetof(ElfHeader, phoff) == 0x20);
static_assert(offsetof(ElfHeader, phentsize) == 0x36);

struct ProgramHeader {
    u32 type;
    u32 flags;
    u64 offset; // position of the bytes in the plain ELF file (see the SELF note above)
    u64 vaddr;
    u64 paddr;
    u64 filesz;
    u64 memsz;
    u64 align;
};
static_assert(sizeof(ProgramHeader) == 0x38);
static_assert(offsetof(ProgramHeader, vaddr) == 0x10);
static_assert(offsetof(ProgramHeader, filesz) == 0x20);

// Program header types beyond the ones in module_image.h.
inline constexpr u32 kPtInterp = 3;
inline constexpr u32 kPtSceComment = 0x6FFFFF00;
inline constexpr u32 kPtSceLibVersion = 0x6FFFFF01;

struct DynamicEntry {
    u64 tag;
    u64 value;
};
static_assert(sizeof(DynamicEntry) == 0x10);

struct SymbolEntry {
    u32 name; // offset into the string table
    u8 info;  // binding in the high 4 bits, type in the low 4
    u8 other;
    u16 shndx; // 0 = undefined: the module imports the symbol
    u64 value;
    u64 size;
};
static_assert(sizeof(SymbolEntry) == 0x18);
static_assert(offsetof(SymbolEntry, value) == 0x08);

struct RelaEntry {
    u64 offset;
    u64 info; // relocation type in the low 32 bits, symbol index in the high 32
    s64 addend;
};
static_assert(sizeof(RelaEntry) == 0x18);

// Symbol bindings and types (the two halves of SymbolEntry::info).
inline constexpr u8 kStbLocal = 0;
inline constexpr u8 kStbGlobal = 1;
inline constexpr u8 kStbWeak = 2;
inline constexpr u8 kSttNone = 0;
inline constexpr u8 kSttObject = 1;
inline constexpr u8 kSttFunction = 2;
inline constexpr u8 kSttTls = 6;

// ---- dynamic tags ----------------------------------------------------------------------------
//
// Standard tags keep their ELF meaning and hold virtual addresses. Sony's tags (0x610000xx)
// describe the linking tables; those hold offsets into the SCE_DYNLIBDATA segment, which is
// read from the file and never mapped.

inline constexpr u64 kDtNull = 0;
inline constexpr u64 kDtNeeded = 1;          // string: file name of a library this one needs
inline constexpr u64 kDtPltRelSize = 2;
inline constexpr u64 kDtPltGot = 3;
inline constexpr u64 kDtHash = 4;
inline constexpr u64 kDtStrTab = 5;
inline constexpr u64 kDtSymTab = 6;
inline constexpr u64 kDtRela = 7;
inline constexpr u64 kDtRelaSize = 8;
inline constexpr u64 kDtRelaEnt = 9;
inline constexpr u64 kDtStrSize = 10;
inline constexpr u64 kDtSymEnt = 11;
inline constexpr u64 kDtInit = 12;
inline constexpr u64 kDtFini = 13;
inline constexpr u64 kDtSoName = 14;         // string
inline constexpr u64 kDtSymbolic = 16;
inline constexpr u64 kDtPltRel = 20;
inline constexpr u64 kDtDebug = 21;
inline constexpr u64 kDtTextRel = 22;
inline constexpr u64 kDtJmpRel = 23;
inline constexpr u64 kDtBindNow = 24;
inline constexpr u64 kDtInitArray = 25;
inline constexpr u64 kDtFiniArray = 26;
inline constexpr u64 kDtInitArraySize = 27;
inline constexpr u64 kDtFiniArraySize = 28;
inline constexpr u64 kDtFlags = 30;
inline constexpr u64 kDtPreinitArray = 32;
inline constexpr u64 kDtPreinitArraySize = 33;

inline constexpr u64 kDtSceFingerprint = 0x61000007;
inline constexpr u64 kDtSceOriginalFilename = 0x61000009; // string
inline constexpr u64 kDtSceModuleInfo = 0x6100000D;       // this module: see ModuleTagValue
inline constexpr u64 kDtSceNeededModule = 0x6100000F;     // a module this one imports from
inline constexpr u64 kDtSceModuleAttr = 0x61000011;
inline constexpr u64 kDtSceExportLib = 0x61000013;        // a library this module exports
inline constexpr u64 kDtSceImportLib = 0x61000015;        // a library this module imports from
inline constexpr u64 kDtSceExportLibAttr = 0x61000017;
inline constexpr u64 kDtSceImportLibAttr = 0x61000019;
inline constexpr u64 kDtSceHash = 0x61000025;             // System V hash table of the symbols
inline constexpr u64 kDtScePltGot = 0x61000027;           // virtual address
inline constexpr u64 kDtSceJmpRel = 0x61000029;           // PLT relocation table
inline constexpr u64 kDtScePltRel = 0x6100002B;           // kind of its entries (7 = with addend)
inline constexpr u64 kDtScePltRelSize = 0x6100002D;
inline constexpr u64 kDtSceRela = 0x6100002F;             // relocation table
inline constexpr u64 kDtSceRelaSize = 0x61000031;
inline constexpr u64 kDtSceRelaEnt = 0x61000033;
inline constexpr u64 kDtSceStrTab = 0x61000035;
inline constexpr u64 kDtSceStrSize = 0x61000037;
inline constexpr u64 kDtSceSymTab = 0x61000039;
inline constexpr u64 kDtSceSymEnt = 0x6100003B;
inline constexpr u64 kDtSceHashSize = 0x6100003D;
inline constexpr u64 kDtSceSymTabSize = 0x6100003F;

// Value of DT_SCE_MODULE_INFO / DT_SCE_NEEDED_MODULE and of DT_SCE_IMPORT_LIB / DT_SCE_EXPORT_LIB:
//     bits  0..31  offset of the name in the string table
//     bits 32..47  version (modules: minor in the low byte, major in the high byte;
//                  libraries: one 16-bit number, split the same way here)
//     bits 48..63  id, the number symbol names refer to
constexpr u32 TagNameOffset(u64 value) { return static_cast<u32>(value); }
constexpr u8 TagVersionMinor(u64 value) { return static_cast<u8>(value >> 32); }
constexpr u8 TagVersionMajor(u64 value) { return static_cast<u8>(value >> 40); }
constexpr u16 TagId(u64 value) { return static_cast<u16>(value >> 48); }

} // namespace Loader
