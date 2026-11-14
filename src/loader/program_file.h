// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <string>
#include <vector>

#include "base/types.h"
#include "loader/byte_view.h"
#include "loader/file_formats.h"

// The physical layer of the reader: what kind of file this is (SELF container or bare ELF64),
// its ELF header, its program headers, and where the bytes of each program header are in the
// file. Nothing here interprets the contents of a segment.
namespace Loader {

// How the bytes of a program header were found.
enum class DataSource : u8 {
    None,      // the header has no bytes in the file (p_filesz 0), or they could not be found
    ElfOffset, // bare ELF: at p_offset
    SelfEntry, // SELF: carried by an entry of its own
    Nested,    // SELF: no entry; its ELF offsets fall inside a header that has one
};

struct LocatedHeader {
    ProgramHeader ph{};
    DataSource source = DataSource::None;
    u64 file_offset = 0; // of the first of ph.filesz bytes; valid when source != None
    u32 self_entry = 0;  // index of the entry (SelfEntry)
    u32 outer = 0;       // index of the header that contains this one (Nested)

    bool HasData() const { return source != DataSource::None; }
};

struct ProgramFile {
    bool is_self = false;
    u64 elf_offset = 0; // position of the ELF header in the file
    ElfHeader elf{};
    std::vector<LocatedHeader> headers; // index = program header index

    // First program header of a type, or null.
    const LocatedHeader* Find(u32 type) const;
    // The bytes of a header; an empty view when it has none.
    ByteView Bytes(ByteView file, const LocatedHeader& header) const;
};

// Reads the container and the ELF headers and locates every program header's bytes. Guarantees
// on success: for each header with HasData(), [file_offset, file_offset + ph.filesz) lies inside
// the file. Fails (with a message in `error`) for files that are not a PS4 x86-64 program, that
// are truncated, or whose SELF entries are still encrypted or compressed.
bool ReadProgramFile(ByteView file, ProgramFile* out, std::string* error);

// Short text for a program header type: "PT_LOAD", "SCE_RELRO", or the number.
std::string ProgramHeaderTypeName(u32 type);

} // namespace Loader
